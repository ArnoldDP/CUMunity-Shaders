#include "Frames.h"

#include "Globals.h"
#include "Utils/D3D.h"

#include <DirectXPackedVector.h>
#include <DirectXTex.h>
#include <chrono>
#include <cmath>

namespace SkinFrames
{
	namespace
	{
		// Islands of a body layout sit a few texels apart at this size, so filtering does not reach a neighbour.
		constexpr int MapSize = 512;
		constexpr int DilationPasses = 8;
		constexpr uint32_t MaxVertices = 1u << 18;
		constexpr uint32_t MaxTriangles = 1u << 19;
		/// More texels than this fraction holding two places on the mesh means the layout overlaps itself.
		constexpr float MaxConflicts = 0.02f;
		/// Two triangles that share a texel belong together when their positions there are this close, squared.
		constexpr float SamePlace = 4.0f;
		/// Positions are stored as 16-bit fractions of this range around the origin; a humanoid mesh fits well inside.
		constexpr float Range = 128.0f;
		/// A triangle that packs up to this many times the usual surface into its UVs is still fully trusted;
		/// trust reaches zero at twice that.
		constexpr float TrustedStretch = 3.0f;
		/// The normal map is read back at the first mip no wider than this: one texel per vertex is plenty.
		constexpr uint32_t NormalMapSize = 256;
		/// Mesh units over which the shape comparison is smoothed. Larger than sculpted detail such as abdominal
		/// muscles or collarbones, which the correction must leave alone; smaller than a breast, belly or thigh.
		constexpr float ShapeScale = 4.5f;
		/// Vertices closer than this, per axis, are one point of the surface: UV seams split them.
		constexpr float WeldDistance = 0.02f;
		/// The stored normal change spans this range per channel.
		constexpr float ChangeRange = 2.0f;

		struct V3
		{
			float x = 0, y = 0, z = 0;
			V3 operator+(const V3& a_other) const { return { x + a_other.x, y + a_other.y, z + a_other.z }; }
			V3 operator-(const V3& a_other) const { return { x - a_other.x, y - a_other.y, z - a_other.z }; }
			V3 operator*(float a_scale) const { return { x * a_scale, y * a_scale, z * a_scale }; }
		};
		float Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		V3 Cross(const V3& a, const V3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		V3 Normalized(const V3& a_value)
		{
			const float length = std::sqrt(Dot(a_value, a_value));
			return length > 1e-20f && std::isfinite(length) ? a_value * (1.0f / length) : V3{};
		}

		struct Mesh
		{
			std::vector<V3> positions;
			std::vector<std::array<float, 2>> uvs;
			std::vector<uint16_t> indices;
		};

		/// One mip of the shape's normal map as it sits in video memory, still in the texture's own format.
		struct Pixels
		{
			uint32_t width = 0, height = 0;
			DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
			size_t rowPitch = 0;
			std::vector<uint8_t> bytes;
		};

		uint64_t Hash(uint64_t a_hash, const void* a_data, size_t a_bytes)
		{
			const auto* bytes = static_cast<const uint8_t*>(a_data);
			for (size_t i = 0; i < a_bytes; ++i)
				a_hash = (a_hash ^ bytes[i]) * 1099511628211ull;
			return a_hash;
		}

		struct VertexData
		{
			const uint8_t* data = nullptr;
			uint32_t count = 0, stride = 0, uvOffset = 0;
			const RE::NiSkinPartition* partitions = nullptr;
		};

		std::optional<VertexData> Locate(RE::BSGeometry* a_geometry)
		{
			if (!a_geometry || a_geometry->AsDynamicTriShape())
				return std::nullopt;
			const auto& skin = a_geometry->GetGeometryRuntimeData().skinInstance;
			const auto* partitions = skin ? skin->skinPartition.get() : nullptr;
			if (!partitions || partitions->partitions.empty())
				return std::nullopt;
			const auto* buffer = partitions->partitions[0].buffData;
			const uint32_t vertexCount = partitions->vertexCount;
			if (!buffer || !buffer->rawVertexData || vertexCount < 3 || vertexCount > MaxVertices)
				return std::nullopt;
			auto desc = buffer->vertexDesc;
			using Vertex = RE::BSGraphics::Vertex;
			if (!desc.HasFlag(Vertex::VF_VERTEX) || !desc.HasFlag(Vertex::VF_UV))
				return std::nullopt;
			const uint32_t stride = desc.GetSize();
			const uint32_t uvOffset = desc.GetAttributeOffset(Vertex::VA_TEXCOORD0);
			if (stride < 20 || uvOffset + 4 > stride)
				return std::nullopt;
			return VertexData{ buffer->rawVertexData, vertexCount, stride, uvOffset, partitions };
		}

		/// Copies what the bake needs out of the shape's CPU-side vertex data.
		std::optional<Mesh> Read(RE::BSGeometry* a_geometry)
		{
			const auto source = Locate(a_geometry);
			if (!source)
				return std::nullopt;
			Mesh mesh;
			mesh.positions.resize(source->count);
			mesh.uvs.resize(source->count);
			for (uint32_t i = 0; i < source->count; ++i) {
				const uint8_t* vertex = source->data + size_t(i) * source->stride;
				std::memcpy(&mesh.positions[i], vertex, sizeof(V3));
				uint16_t packed[2];
				std::memcpy(packed, vertex + source->uvOffset, sizeof(packed));
				mesh.uvs[i] = { DirectX::PackedVector::XMConvertHalfToFloat(packed[0]), DirectX::PackedVector::XMConvertHalfToFloat(packed[1]) };
			}
			for (const auto& partition : source->partitions->partitions) {
				if (!partition.triList)
					continue;
				const size_t count = size_t(partition.triangles) * 3;
				if (mesh.indices.size() + count > size_t(MaxTriangles) * 3)
					return std::nullopt;
				mesh.indices.insert(mesh.indices.end(), partition.triList, partition.triList + count);
			}
			if (mesh.indices.size() < 3)
				return std::nullopt;
			for (const auto index : mesh.indices)
				if (index >= source->count)
					return std::nullopt;
			return mesh;
		}

		ID3D11Resource* Resource(RE::NiSourceTexture* a_texture)
		{
			return a_texture && a_texture->rendererTexture ? REX::W32::AsReal(a_texture->rendererTexture->texture) : nullptr;
		}

		/// Copies one small mip of the normal map out of video memory. Render thread only.
		std::optional<Pixels> ReadNormalMap(RE::NiSourceTexture* a_texture)
		{
			auto* resource = Resource(a_texture);
			if (!resource)
				return std::nullopt;
			winrt::com_ptr<ID3D11Texture2D> source;
			if (FAILED(resource->QueryInterface(IID_PPV_ARGS(source.put()))))
				return std::nullopt;
			D3D11_TEXTURE2D_DESC desc{};
			source->GetDesc(&desc);
			if (desc.SampleDesc.Count != 1 || !desc.MipLevels || !desc.Width || !desc.Height)
				return std::nullopt;
			uint32_t mip = 0;
			while (mip + 1 < desc.MipLevels && (desc.Width >> mip) > NormalMapSize)
				++mip;
			Pixels pixels;
			pixels.width = std::max(1u, desc.Width >> mip);
			pixels.height = std::max(1u, desc.Height >> mip);
			pixels.format = desc.Format;
			// A map without small mips would mean copying megabytes on the render thread.
			if (pixels.width > NormalMapSize * 4 || pixels.height > NormalMapSize * 4)
				return std::nullopt;
			size_t slicePitch = 0;
			if (FAILED(DirectX::ComputePitch(desc.Format, pixels.width, pixels.height, pixels.rowPitch, slicePitch)) || !pixels.rowPitch || !slicePitch)
				return std::nullopt;

			D3D11_TEXTURE2D_DESC stagingDesc{};
			stagingDesc.Width = pixels.width;
			stagingDesc.Height = pixels.height;
			stagingDesc.MipLevels = 1;
			stagingDesc.ArraySize = 1;
			stagingDesc.Format = desc.Format;
			stagingDesc.SampleDesc.Count = 1;
			stagingDesc.Usage = D3D11_USAGE_STAGING;
			stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			winrt::com_ptr<ID3D11Texture2D> staging;
			if (FAILED(globals::d3d::device->CreateTexture2D(&stagingDesc, nullptr, staging.put())))
				return std::nullopt;
			auto* context = globals::d3d::context;
			context->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, source.get(), D3D11CalcSubresource(mip, 0, desc.MipLevels), nullptr);
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)))
				return std::nullopt;
			const size_t rows = slicePitch / pixels.rowPitch;
			pixels.bytes.resize(slicePitch);
			const size_t rowBytes = std::min<size_t>(pixels.rowPitch, mapped.RowPitch);
			for (size_t row = 0; row < rows; ++row)
				std::memcpy(pixels.bytes.data() + row * pixels.rowPitch, static_cast<const uint8_t*>(mapped.pData) + row * mapped.RowPitch, rowBytes);
			context->Unmap(staging.get(), 0);
			return pixels;
		}

		/// The model-space normals of the read-back mip, as the lighting shader decodes them. Empty when the
		/// texture's format cannot be decoded.
		std::vector<V3> DecodeNormals(const Pixels& a_pixels)
		{
			const bool srgb = DirectX::IsSRGB(a_pixels.format);
			// Stored values are wanted, so an sRGB format is decoded as its plain twin and linearized by hand.
			DXGI_FORMAT format = DirectX::MakeLinear(DirectX::MakeTypelessUNORM(a_pixels.format));
			DirectX::Image image{};
			image.width = a_pixels.width;
			image.height = a_pixels.height;
			image.format = format;
			image.rowPitch = a_pixels.rowPitch;
			image.slicePitch = a_pixels.bytes.size();
			image.pixels = const_cast<uint8_t*>(a_pixels.bytes.data());

			DirectX::ScratchImage converted;
			const DirectX::Image* plain = &image;
			if (DirectX::IsCompressed(format)) {
				if (FAILED(DirectX::Decompress(image, DXGI_FORMAT_R8G8B8A8_UNORM, converted)))
					return {};
				plain = converted.GetImage(0, 0, 0);
			} else if (format != DXGI_FORMAT_R8G8B8A8_UNORM) {
				if (FAILED(DirectX::Convert(image, DXGI_FORMAT_R8G8B8A8_UNORM, DirectX::TEX_FILTER_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT, converted)))
					return {};
				plain = converted.GetImage(0, 0, 0);
			}
			if (!plain || !plain->pixels || plain->width != a_pixels.width || plain->height != a_pixels.height)
				return {};

			const auto channel = [srgb](uint8_t a_value) {
				float value = a_value / 255.0f;
				if (srgb)
					value = value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
				return value * 2.0f - 1.0f;
			};
			std::vector<V3> normals(size_t(a_pixels.width) * a_pixels.height);
			for (uint32_t y = 0; y < a_pixels.height; ++y) {
				const uint8_t* row = plain->pixels + size_t(y) * plain->rowPitch;
				for (uint32_t x = 0; x < a_pixels.width; ++x) {
					// Lighting.hlsl: normal.xyz = normal.xzy * 2 - 1.
					normals[size_t(y) * a_pixels.width + x] = { channel(row[x * 4]), channel(row[x * 4 + 2]), channel(row[x * 4 + 1]) };
				}
			}
			return normals;
		}

		V3 SampleNormal(const std::vector<V3>& a_normals, uint32_t a_width, uint32_t a_height, float a_u, float a_v)
		{
			if (!std::isfinite(a_u) || !std::isfinite(a_v))
				return {};
			const float x = (a_u - std::floor(a_u)) * a_width - 0.5f, y = (a_v - std::floor(a_v)) * a_height - 0.5f;
			const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
			const float fx = x - x0, fy = y - y0;
			const auto at = [&](int a_x, int a_y) {
				const int wrappedX = ((a_x % int(a_width)) + int(a_width)) % int(a_width);
				const int wrappedY = ((a_y % int(a_height)) + int(a_height)) % int(a_height);
				return a_normals[size_t(wrappedY) * a_width + wrappedX];
			};
			return (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) + (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
		}

		/// How the mesh's own large-scale shape differs from the one its normal map was sculpted on, as a change to
		/// add to the map's normal at each vertex. Both shapes are compared only above ShapeScale, so whatever the
		/// map sculpts below that scale stays as authored. Empty when there is nothing to compare.
		std::vector<V3> ShapeChange(const Mesh& a_mesh, const Pixels& a_pixels, float& a_meanChange)
		{
			const auto mapNormals = DecodeNormals(a_pixels);
			if (mapNormals.empty())
				return {};
			const size_t vertexCount = a_mesh.positions.size();

			// UV seams split vertices; the surface is continuous, so the comparison runs on welded points.
			std::vector<uint32_t> weld(vertexCount);
			uint32_t pointCount = 0;
			{
				std::unordered_map<uint64_t, uint32_t> points;
				points.reserve(vertexCount);
				const auto cell = [](float a_value) { return uint64_t(int64_t(std::lround(a_value / WeldDistance)) + (1 << 20)) & 0x1FFFFF; };
				for (size_t i = 0; i < vertexCount; ++i) {
					const auto& position = a_mesh.positions[i];
					const uint64_t key = cell(position.x) | (cell(position.y) << 21) | (cell(position.z) << 42);
					const auto [found, added] = points.try_emplace(key, pointCount);
					if (added)
						++pointCount;
					weld[i] = found->second;
				}
			}

			std::vector<V3> shape(pointCount), sculpt(pointCount);
			std::vector<std::vector<uint32_t>> neighbours(pointCount);
			double edgeSum = 0;
			size_t edgeCount = 0;
			for (size_t i = 0; i + 2 < a_mesh.indices.size(); i += 3) {
				const uint16_t corner[3]{ a_mesh.indices[i], a_mesh.indices[i + 1], a_mesh.indices[i + 2] };
				// Not normalized: larger triangles weigh more.
				const V3 faceNormal = Cross(a_mesh.positions[corner[1]] - a_mesh.positions[corner[0]], a_mesh.positions[corner[2]] - a_mesh.positions[corner[0]]);
				if (!std::isfinite(faceNormal.x + faceNormal.y + faceNormal.z))
					continue;
				for (int k = 0; k < 3; ++k) {
					const uint32_t from = weld[corner[k]], to = weld[corner[(k + 1) % 3]];
					shape[from] = shape[from] + faceNormal;
					if (from == to)
						continue;
					neighbours[from].push_back(to);
					neighbours[to].push_back(from);
					const V3 edge = a_mesh.positions[corner[k]] - a_mesh.positions[corner[(k + 1) % 3]];
					edgeSum += std::sqrt(Dot(edge, edge));
					++edgeCount;
				}
			}
			if (!edgeCount)
				return {};
			for (size_t i = 0; i < vertexCount; ++i)
				sculpt[weld[i]] = sculpt[weld[i]] + Normalized(SampleNormal(mapNormals, a_pixels.width, a_pixels.height, a_mesh.uvs[i][0], a_mesh.uvs[i][1]));

			// Triangle winding says which side is out only by convention; the normal map says it for certain.
			double agreement = 0;
			for (uint32_t i = 0; i < pointCount; ++i) {
				shape[i] = Normalized(shape[i]);
				sculpt[i] = Normalized(sculpt[i]);
				agreement += Dot(shape[i], sculpt[i]);
			}
			if (agreement < 0)
				for (auto& normal : shape)
					normal = normal * -1.0f;
			// A map that does not describe this mesh at all (wrong space, a flat placeholder) gives no usable comparison.
			if (std::abs(agreement) < pointCount * 0.5)
				return {};

			const float meanEdge = float(edgeSum / edgeCount);
			if (!(meanEdge > 1e-4f))
				return {};
			// Each pass spreads a value over about 0.65 of an edge length.
			const float reach = ShapeScale / meanEdge;
			const int passes = std::clamp(int(std::lround(reach * reach * 2.3f)), 2, 96);
			const auto smooth = [&](std::vector<V3>& a_field) {
				std::vector<V3> next(a_field.size());
				for (int pass = 0; pass < passes; ++pass) {
					for (uint32_t i = 0; i < pointCount; ++i) {
						V3 sum = a_field[i];
						for (const auto neighbour : neighbours[i])
							sum = sum + a_field[neighbour];
						next[i] = sum * (1.0f / float(neighbours[i].size() + 1));
					}
					a_field.swap(next);
				}
				for (auto& value : a_field)
					value = Normalized(value);
			};
			smooth(shape);
			smooth(sculpt);

			std::vector<V3> change(vertexCount);
			double total = 0;
			for (size_t i = 0; i < vertexCount; ++i) {
				const uint32_t point = weld[i];
				if (Dot(shape[point], shape[point]) < 0.5f || Dot(sculpt[point], sculpt[point]) < 0.5f)
					continue;
				change[i] = shape[point] - sculpt[point];
				total += std::sqrt(Dot(change[i], change[i]));
			}
			a_meanChange = float(total / vertexCount);
			return change;
		}

		/// Rasterizes a value per vertex into UV space. With a_samePlace above zero, two triangles that put values
		/// further apart than that (squared) on one texel count as an overlap, and too many return nothing.
		std::vector<V3> Rasterize(const Mesh& a_mesh, const std::vector<V3>& a_values, float a_samePlace)
		{
			constexpr int size = MapSize;
			std::vector<V3> texels(size_t(size) * size);
			std::vector<uint8_t> covered(size_t(size) * size);
			size_t filled = 0, conflicts = 0;
			for (size_t i = 0; i + 2 < a_mesh.indices.size(); i += 3) {
				const uint16_t corner[3]{ a_mesh.indices[i], a_mesh.indices[i + 1], a_mesh.indices[i + 2] };
				float px[3], py[3];
				bool finite = true;
				for (int k = 0; k < 3; ++k) {
					px[k] = a_mesh.uvs[corner[k]][0] * size - 0.5f;
					py[k] = a_mesh.uvs[corner[k]][1] * size - 0.5f;
					finite = finite && std::isfinite(px[k]) && std::isfinite(py[k]);
				}
				if (!finite)
					continue;
				const float area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
				if (std::abs(area) < 1e-9f)
					continue;
				const int x0 = std::max(0, int(std::floor(std::min({ px[0], px[1], px[2] }))));
				const int x1 = std::min(size - 1, int(std::ceil(std::max({ px[0], px[1], px[2] }))));
				const int y0 = std::max(0, int(std::floor(std::min({ py[0], py[1], py[2] }))));
				const int y1 = std::min(size - 1, int(std::ceil(std::max({ py[0], py[1], py[2] }))));
				for (int y = y0; y <= y1; ++y) {
					for (int x = x0; x <= x1; ++x) {
						const float w0 = ((px[1] - x) * (py[2] - y) - (px[2] - x) * (py[1] - y)) / area;
						const float w1 = ((px[2] - x) * (py[0] - y) - (px[0] - x) * (py[2] - y)) / area;
						const float w2 = 1.0f - w0 - w1;
						if (w0 < -1e-3f || w1 < -1e-3f || w2 < -1e-3f)
							continue;
						const V3 value = a_values[corner[0]] * w0 + a_values[corner[1]] * w1 + a_values[corner[2]] * w2;
						const size_t pixel = size_t(y) * size + x;
						if (covered[pixel]) {
							// Triangles that share an edge agree here; two halves of a mirrored layout do not.
							if (const V3 apart = texels[pixel] - value; a_samePlace > 0 && Dot(apart, apart) > a_samePlace)
								++conflicts;
							continue;
						}
						covered[pixel] = 1;
						texels[pixel] = value;
						++filled;
					}
				}
			}
			if (!filled || float(conflicts) > float(filled) * MaxConflicts)
				return {};

			// Filtering reads past island borders.
			for (int pass = 0; pass < DilationPasses; ++pass) {
				const auto before = covered;
				for (int y = 0; y < size; ++y) {
					for (int x = 0; x < size; ++x) {
						const size_t pixel = size_t(y) * size + x;
						if (before[pixel])
							continue;
						V3 sum;
						int count = 0;
						constexpr int steps[4][2]{ { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
						for (const auto& step : steps) {
							const int nx = x + step[0], ny = y + step[1];
							if (nx < 0 || ny < 0 || nx >= size || ny >= size || !before[size_t(ny) * size + nx])
								continue;
							sum = sum + texels[size_t(ny) * size + nx];
							++count;
						}
						if (!count)
							continue;
						texels[pixel] = sum * (1.0f / count);
						covered[pixel] = 1;
					}
				}
			}
			return texels;
		}

		/// Per texel, how far the position there can be relied on: it drops to zero where the layout squeezes so
		/// much surface into a texel that the map cannot tell the positions apart.
		std::vector<float> Trust(const Mesh& a_mesh)
		{
			constexpr int size = MapSize;
			std::vector<float> result(size_t(size) * size, 1.0f);
			for (size_t i = 0; i + 2 < a_mesh.indices.size(); i += 3) {
				const uint16_t a = a_mesh.indices[i], b = a_mesh.indices[i + 1], c = a_mesh.indices[i + 2];
				const V3 edge1 = a_mesh.positions[b] - a_mesh.positions[a];
				const V3 edge2 = a_mesh.positions[c] - a_mesh.positions[a];
				const float du1 = a_mesh.uvs[b][0] - a_mesh.uvs[a][0], dv1 = a_mesh.uvs[b][1] - a_mesh.uvs[a][1];
				const float du2 = a_mesh.uvs[c][0] - a_mesh.uvs[a][0], dv2 = a_mesh.uvs[c][1] - a_mesh.uvs[a][1];
				const float determinant = du1 * dv2 - du2 * dv1;
				if (!std::isfinite(determinant))
					continue;
				float trust = 0;
				if (std::abs(determinant) > 1e-12f) {
					// The most mesh units one unit of UV covers in any direction across this triangle.
					const V3 alongU = (edge1 * dv2 - edge2 * dv1) * (1.0f / determinant);
					const V3 alongV = (edge2 * du1 - edge1 * du2) * (1.0f / determinant);
					const float uu = Dot(alongU, alongU), vv = Dot(alongV, alongV), uv = Dot(alongU, alongV);
					const float stretch = std::sqrt((uu + vv) * 0.5f + std::sqrt((uu - vv) * (uu - vv) * 0.25f + uv * uv));
					trust = std::isfinite(stretch) ? std::clamp(2.0f - stretch / (UnitsPerUV * TrustedStretch), 0.0f, 1.0f) : 0.0f;
				}
				if (trust >= 1)
					continue;
				// A squeezed triangle can miss every texel centre, so it marks all texels it touches and their neighbours.
				// Its box can reach texels it does not own; that only costs them some detail.
				const float us[3]{ a_mesh.uvs[a][0], a_mesh.uvs[b][0], a_mesh.uvs[c][0] };
				const float vs[3]{ a_mesh.uvs[a][1], a_mesh.uvs[b][1], a_mesh.uvs[c][1] };
				if (!std::isfinite(us[0] + us[1] + us[2] + vs[0] + vs[1] + vs[2]))
					continue;
				const auto texel = [](float a_coordinate) { return int(std::floor(std::clamp(a_coordinate, -1.0f, 2.0f) * size)); };
				const int x0 = std::max(0, texel(std::min({ us[0], us[1], us[2] })) - 1);
				const int x1 = std::min(size - 1, texel(std::max({ us[0], us[1], us[2] })) + 1);
				const int y0 = std::max(0, texel(std::min({ vs[0], vs[1], vs[2] })) - 1);
				const int y1 = std::min(size - 1, texel(std::max({ vs[0], vs[1], vs[2] })) + 1);
				for (int y = y0; y <= y1; ++y)
					for (int x = x0; x <= x1; ++x)
						result[size_t(y) * size + x] = std::min(result[size_t(y) * size + x], trust);
			}
			return result;
		}

		/// Layer 0: mesh position and trust. Layer 1: the normal change for the mesh's shape, zero when a_change is empty.
		winrt::com_ptr<ID3D11ShaderResourceView> Upload(const std::vector<V3>& a_positions, const std::vector<float>& a_trust, const std::vector<V3>& a_change, uint64_t a_key)
		{
			const auto encode = [](float a_value, float a_range) {
				return uint16_t(std::clamp(std::lround((a_value / (a_range * 2) + 0.5f) * 65535.0f), 0l, 65535l));
			};
			const size_t texelCount = a_positions.size();
			std::vector<uint16_t> position(texelCount * 4), change(texelCount * 4);
			for (size_t pixel = 0; pixel < texelCount; ++pixel) {
				const auto& value = a_positions[pixel];
				position[pixel * 4] = encode(value.x, Range);
				position[pixel * 4 + 1] = encode(value.y, Range);
				position[pixel * 4 + 2] = encode(value.z, Range);
				position[pixel * 4 + 3] = uint16_t(std::lround(std::clamp(a_trust[pixel], 0.0f, 1.0f) * 65535.0f));
				const V3 turned = a_change.empty() ? V3{} : a_change[pixel];
				change[pixel * 4] = encode(turned.x, ChangeRange);
				change[pixel * 4 + 1] = encode(turned.y, ChangeRange);
				change[pixel * 4 + 2] = encode(turned.z, ChangeRange);
				change[pixel * 4 + 3] = 65535;
			}
			const D3D11_SUBRESOURCE_DATA initial[2]{ { position.data(), MapSize * 8, 0 }, { change.data(), MapSize * 8, 0 } };

			// One mip: lower ones would average values across neighbouring islands.
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = desc.Height = MapSize;
			desc.MipLevels = 1;
			desc.ArraySize = 2;
			desc.Format = DXGI_FORMAT_R16G16B16A16_UNORM;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_IMMUTABLE;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			winrt::com_ptr<ID3D11Texture2D> texture;
			DX::ThrowIfFailed(globals::d3d::device->CreateTexture2D(&desc, initial, texture.put()));
			Util::SetResourceName(texture.get(), "Skin::BodyMap %016llX", a_key);
			D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
			viewDesc.Format = desc.Format;
			viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
			viewDesc.Texture2DArray.MipLevels = 1;
			viewDesc.Texture2DArray.ArraySize = 2;
			winrt::com_ptr<ID3D11ShaderResourceView> view;
			DX::ThrowIfFailed(globals::d3d::device->CreateShaderResourceView(texture.get(), &viewDesc, view.put()));
			Util::SetResourceName(view.get(), "Skin::BodyMap %016llX SRV", a_key);
			return view;
		}

		/// How many mesh units one unit of UV covers, over the whole shape. Logged to tune the shared reference.
		float MeasureUnitsPerUV(const Mesh& a_mesh)
		{
			double surface = 0, layout = 0;
			for (size_t i = 0; i + 2 < a_mesh.indices.size(); i += 3) {
				const uint16_t a = a_mesh.indices[i], b = a_mesh.indices[i + 1], c = a_mesh.indices[i + 2];
				const V3 normal = Cross(a_mesh.positions[b] - a_mesh.positions[a], a_mesh.positions[c] - a_mesh.positions[a]);
				const float area = std::sqrt(Dot(normal, normal));
				const float du1 = a_mesh.uvs[b][0] - a_mesh.uvs[a][0], dv1 = a_mesh.uvs[b][1] - a_mesh.uvs[a][1];
				const float du2 = a_mesh.uvs[c][0] - a_mesh.uvs[a][0], dv2 = a_mesh.uvs[c][1] - a_mesh.uvs[a][1];
				const float uvArea = std::abs(du1 * dv2 - du2 * dv1);
				if (std::isfinite(area) && std::isfinite(uvArea)) {
					surface += area;
					layout += uvArea;
				}
			}
			return layout > 0 ? float(std::sqrt(surface / layout)) : 0.0f;
		}

		void Bake(Entry& a_entry, const Mesh& a_mesh, const std::optional<Pixels>& a_normalMap)
		{
			try {
				const auto start = std::chrono::steady_clock::now();
				for (const auto& position : a_mesh.positions)
					if (!(std::abs(position.x) < Range && std::abs(position.y) < Range && std::abs(position.z) < Range))
						throw std::runtime_error("it is larger than the stored range");
				const auto positions = Rasterize(a_mesh, a_mesh.positions, SamePlace);
				if (positions.empty())
					throw std::runtime_error("its UV layout overlaps itself");
				std::vector<V3> change;
				if (a_normalMap) {
					float meanChange = 0;
					if (const auto perVertex = ShapeChange(a_mesh, *a_normalMap, meanChange); !perVertex.empty()) {
						change = Rasterize(a_mesh, perVertex, 0);
						a_entry.meanChange = meanChange;
					}
				}
				a_entry.view = Upload(positions, Trust(a_mesh), change, a_entry.key);
				a_entry.corrected = !change.empty();
				a_entry.valid = true;
				const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
				logger::info("[Advanced Skin] Body map {:016X} baked in {} ms ({} vertices, {} triangles, {:.1f} units per UV, shape change {})", a_entry.key, elapsed,
					a_entry.vertexCount, a_entry.triangleCount, MeasureUnitsPerUV(a_mesh), a_entry.corrected ? fmt::format("{:.3f}", a_entry.meanChange) : std::string("not available"));
			} catch (const std::exception& e) {
				a_entry.view = nullptr;
				a_entry.valid = false;
				logger::warn("[Advanced Skin] No body map for shape {:016X} ({} vertices): {}", a_entry.key, a_entry.vertexCount, e.what());
			}
			a_entry.done = true;
		}

		std::mutex cacheMutex;
		/// Shapes that use a map keep it alive; a map nothing draws any more is released.
		std::unordered_map<uint64_t, std::weak_ptr<Entry>> cache;
	}

	uint64_t Fingerprint(RE::BSGeometry* a_geometry, RE::NiSourceTexture* a_normal)
	{
		const auto source = Locate(a_geometry);
		if (!source)
			return 1;
		uint64_t hash = 14695981039346656037ull;
		const void* pointers[2]{ source->data, Resource(a_normal) };
		hash = Hash(hash, pointers, sizeof(pointers));
		hash = Hash(hash, &source->count, sizeof(source->count));
		// A handful of positions spread over the buffer: morphs written in place move nearly all of them.
		constexpr uint32_t samples = 24;
		for (uint32_t i = 0; i < samples; ++i) {
			const size_t vertex = size_t(i) * (source->count - 1) / (samples - 1);
			hash = Hash(hash, source->data + vertex * source->stride, sizeof(V3));
		}
		return hash | 2;
	}

	std::shared_ptr<Entry> Request(RE::BSGeometry* a_geometry, RE::NiSourceTexture* a_normal)
	{
		auto mesh = Read(a_geometry);
		if (!mesh)
			return {};
		auto normalMap = ReadNormalMap(a_normal);
		uint64_t key = 14695981039346656037ull;
		key = Hash(key, mesh->positions.data(), mesh->positions.size() * sizeof(V3));
		key = Hash(key, mesh->uvs.data(), mesh->uvs.size() * sizeof(mesh->uvs[0]));
		key = Hash(key, mesh->indices.data(), mesh->indices.size() * sizeof(uint16_t));
		if (normalMap)
			key = Hash(key, normalMap->bytes.data(), normalMap->bytes.size());

		std::lock_guard lock(cacheMutex);
		auto& slot = cache[key];
		auto entry = slot.lock();
		if (!entry) {
			entry = std::make_shared<Entry>();
			entry->key = key;
			entry->vertexCount = static_cast<uint32_t>(mesh->positions.size());
			entry->triangleCount = static_cast<uint32_t>(mesh->indices.size() / 3);
			// The entry outlives its job: the future is its last member and joins first.
			entry->job = std::async(std::launch::async, [target = entry.get(), source = std::move(*mesh), pixels = std::move(normalMap)] { Bake(*target, source, pixels); });
			slot = entry;
		}
		return entry;
	}

	std::vector<std::shared_ptr<Entry>> Entries()
	{
		std::lock_guard lock(cacheMutex);
		std::vector<std::shared_ptr<Entry>> result;
		result.reserve(cache.size());
		for (auto it = cache.begin(); it != cache.end();) {
			if (auto entry = it->second.lock()) {
				result.push_back(std::move(entry));
				++it;
			} else {
				it = cache.erase(it);
			}
		}
		return result;
	}
}
