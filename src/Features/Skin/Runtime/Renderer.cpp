#include "Features/Skin.h"

#include "CSEditor/EditorWindow.h"
#include "Globals.h"
#include "State.h"
#include "Utils/Game.h"

#include <cmath>

using namespace SkinMaterials;

namespace
{
	constexpr float kGearPatchScale = 0.15f;
}

void Skin::Invalidate(bool a_resources)
{
	++revision;
	if (a_resources) {
		textures.clear();
		library.clear();
		conventionResources.clear();
		for (auto& [geometry, entry] : geometries)
			entry.textures = {};
	}
}

void Skin::SetupResources()
{
	std::lock_guard lock(mutex);
	RestoreBindings();
	detailSampler = nullptr;
	PerGeometryCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<PerGeometryData>(), "Skin::PerGeometryCB");
	perGeometryUploaded = false;
	D3D11_SAMPLER_DESC sampler{};
	sampler.Filter = D3D11_FILTER_ANISOTROPIC;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
	sampler.MaxAnisotropy = 16;
	sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
	sampler.MaxLOD = D3D11_FLOAT32_MAX;
	DX::ThrowIfFailed(globals::d3d::device->CreateSamplerState(&sampler, detailSampler.put()));
	Invalidate(true);
}

void Skin::DataLoaded()
{
	std::lock_guard lock(mutex);
	SkinCharacters::Reload();
	Invalidate(true);
}

void Skin::ReloadResources()
{
	std::lock_guard lock(mutex);
	SkinCharacters::Reload();
	Invalidate(true);
	editor.thumbnailKey.clear();
	// Files may have been edited outside the game. Drafts without unsaved changes follow the files.
	if (!editor.draftKey.empty() && !MaterialDirty())
		LoadMaterialDraft(editor.draftKey, false);
	if (editor.draftTarget && !CharacterDirty()) {
		const auto* saved = SkinCharacters::Find(*SkinCharacters::Get(), editor.draftTarget.key);
		editor.character = editor.characterBaseline = saved ? saved->customization : SkinCharacters::Customization{};
		for (auto& draft : editor.undo)
			draft.character = editor.character;
		for (auto& draft : editor.redo)
			draft.character = editor.character;
	}
}

void Skin::GameReset()
{
	std::lock_guard lock(mutex);
	// References and their 3D are about to be replaced. Materials, character files and drafts do not depend on the save.
	geometries.clear();
	actorWetnessMap.clear();
	pendingViews = {};
	editor.surfaces.clear();
	editor.actor = {};
	Invalidate();
}

void Skin::PostPostLoad()
{
	stl::write_vfunc<0x6, Hooks::SetupGeometry>(RE::VTABLE_BSLightingShader[0]);
	stl::write_vfunc<0x7, Hooks::RestoreGeometry>(RE::VTABLE_BSLightingShader[0]);
}

std::shared_ptr<Skin::TextureEntry> Skin::RequestTexture(const std::string& a_path)
{
	if (a_path.empty())
		return {};
	auto& entry = textures[a_path];
	if (!entry)
		entry = std::make_shared<TextureEntry>();
	return entry;
}

std::string Skin::ConventionTexture(const GeometryEntry& a_entry, std::string_view a_suffix)
{
	constexpr std::array<std::string_view, 4> stripped{ "_msn", "_n", "_d", "_s" };
	for (const auto& key : { a_entry.diffuseKey, a_entry.normalKey, a_entry.specularKey }) {
		if (key.size() <= 4)
			continue;
		std::string base = key.substr(0, key.size() - 4);
		for (const auto suffix : stripped)
			if (base.ends_with(suffix)) {
				base.resize(base.size() - suffix.size());
				break;
			}
		auto path = base + std::string(a_suffix);
		auto [found, inserted] = conventionResources.try_emplace(path, false);
		if (inserted)
			found->second = SkinEditor::ResourceExists(path);
		if (found->second)
			return path;
	}
	return {};
}

SkinLibrary::Pointer Skin::FindMaterial(const std::string& a_key)
{
	if (a_key.empty())
		return std::make_shared<const SkinLibrary::Entry>();
	auto& entry = library[a_key];
	if (!entry)
		entry = std::make_shared<const SkinLibrary::Entry>(SkinLibrary::Read(a_key));
	return entry;
}

SkinMaterials::Material Skin::BaseMaterial(const std::string& a_key)
{
	if (editor.open && !a_key.empty() && a_key == editor.draftKey)
		return Apply({}, editor.material);
	const auto entry = FindMaterial(a_key);
	return entry->definition.status == Status::Valid ? entry->definition.material : SkinMaterials::Material{};
}

bool Skin::HasMaterialOverride(const std::string& a_key)
{
	if (a_key.empty())
		return false;
	if (editor.open && a_key == editor.draftKey)
		return !editor.material.Empty();
	const auto entry = FindMaterial(a_key);
	return entry->definition.status == Status::Valid && !entry->definition.material.Empty();
}

bool Skin::HasOverride(const std::string& a_key, const SkinCharacters::Customization* a_customization)
{
	if (HasMaterialOverride(a_key))
		return true;
	if (!a_customization || a_key.empty())
		return false;
	const auto found = a_customization->materials.find(a_key);
	return found != a_customization->materials.end() && !found->second.Empty();
}

std::string Skin::ResolveActiveKey(const std::string& a_diffuseKey, const std::string& a_normalKey, const SkinCharacters::Customization* a_customization)
{
	if (!a_normalKey.empty() && HasOverride(a_normalKey, a_customization))
		return a_normalKey;
	if (!a_diffuseKey.empty() && HasOverride(a_diffuseKey, a_customization))
		return a_diffuseKey;
	return !a_diffuseKey.empty() ? a_diffuseKey : a_normalKey;
}

const SkinCharacters::Customization* Skin::EditorCustomization() const
{
	return editor.draftTarget ? &editor.character : nullptr;
}

const SkinCharacters::Customization* Skin::FindCustomization(const std::string& a_target, const SkinCharacters::State& a_state) const
{
	if (a_target.empty())
		return nullptr;
	if (editor.open && a_target == editor.draftTarget.key)
		return &editor.character;
	const auto* character = SkinCharacters::Find(a_state, a_target);
	return character ? &character->customization : nullptr;
}

SkinMaterials::Material Skin::Compose(const std::string& a_key, const SkinCharacters::Customization* a_customization, Layer a_upTo)
{
	auto material = BaseMaterial(a_key);
	if (!a_customization || a_upTo == Layer::Material)
		return material;
	material = Apply(material, ScalarsOnly(a_customization->all));
	if (a_upTo == Layer::CharacterMaterial)
		if (const auto found = a_customization->materials.find(a_key); found != a_customization->materials.end())
			material = Apply(material, found->second);
	return material;
}

Skin::GeometryEntry& Skin::Observe(RE::BSGeometry* a_geometry, RE::BSShaderProperty* a_property)
{
	auto& entry = geometries[a_geometry];
	entry.frame = globals::state->frameCount;
	auto* material = static_cast<RE::BSLightingShaderMaterialBase*>(a_property->material);
	auto* actor = SkinSurfaces::Owner(a_geometry);
	const auto actorHandle = actor ? actor->GetHandle() : RE::ActorHandle{};
	if (!entry.geometry || entry.property.get() != a_property || entry.materialPointer != material ||
		entry.textureSet != material->textureSet.get() || entry.diffuse != material->diffuseTexture.get() ||
		entry.normal != material->normalTexture.get() || entry.actor != actorHandle || entry.parent != a_geometry->parent) {
		entry.geometry = RE::NiPointer(a_geometry);
		entry.property = RE::NiPointer(a_property);
		entry.materialPointer = material;
		entry.textureSet = material->textureSet.get();
		entry.diffuse = material->diffuseTexture.get();
		entry.normal = material->normalTexture.get();
		entry.parent = a_geometry->parent;
		entry.actor = actorHandle;
		entry.target = SkinCharacters::TargetOf(actor).key;
		const auto keys = SkinSurfaces::TextureKeys(a_property);
		entry.diffuseKey = keys.diffuse;
		entry.normalKey = keys.normal;
		entry.specularKey = keys.specular;
		entry.activeKey.clear();
		entry.head = SkinSurfaces::IsHead(a_geometry);
		entry.extremity = 0;
		if (actor && !entry.head) {
			const auto part = SkinSurfaces::Describe(a_geometry, actor).part;
			entry.extremity = part == SkinSurfaces::Part::Hands || part == SkinSurfaces::Part::Feet ? 1.0f : 0.0f;
		}
		entry.thickness = SkinSurfaces::HasThickness(a_property);
		entry.wrinkles = nullptr;
		entry.frames = nullptr;
		entry.nextFrames = nullptr;
		entry.shapeFingerprint = 0;
		entry.vertexCount = 0;
		if (entry.head && a_property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals)) {
			if (auto* shape = a_geometry->AsTriShape())
				entry.vertexCount = shape->GetTrishapeRuntimeData().vertexCount;
			entry.wrinkles = SkinWrinkles::Request(actor);
		}
		entry.ready = false;
	}
	if (!entry.head && a_property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals)) {
		if (entry.nextFrames && entry.nextFrames->done) {
			entry.frames = std::move(entry.nextFrames);
			entry.nextFrames = nullptr;
		}
		// Morphs and late-loading textures change what the map must hold. One bake at a time per shape: while a
		// slider is dragged the fingerprint keeps changing, and the last shape is picked up when the bake ends.
		if (!entry.nextFrames) {
			if (const auto fingerprint = SkinFrames::Fingerprint(a_geometry, material->normalTexture.get()); fingerprint != entry.shapeFingerprint) {
				entry.shapeFingerprint = fingerprint;
				auto requested = SkinFrames::Request(a_geometry, material->normalTexture.get());
				if (!entry.frames || !requested)
					entry.frames = std::move(requested);
				else if (requested != entry.frames)
					entry.nextFrames = std::move(requested);
			}
		}
	}
	return entry;
}

void Skin::Prepare(GeometryEntry& a_entry, const SkinCharacters::State& a_state)
{
	a_entry.diagnostic.clear();
	a_entry.textures = {};
	try {
		const auto* customization = FindCustomization(a_entry.target, a_state);
		a_entry.activeKey = ResolveActiveKey(a_entry.diffuseKey, a_entry.normalKey, customization);
		for (const auto& candidate : { a_entry.normalKey, a_entry.diffuseKey }) {
			if (candidate.empty())
				continue;
			const auto source = FindMaterial(candidate);
			if (source->definition.status == Status::Invalid)
				a_entry.diagnostic += source->path + ": " + source->definition.diagnostic + " ";
			if (candidate == a_entry.diffuseKey && a_entry.diffuseKey == a_entry.normalKey)
				break;
		}
		a_entry.effective = Resolve(Compose(a_entry.activeKey, customization, Layer::CharacterMaterial), settings.DefaultProfile);
		for (size_t i = 0; i < ConventionSuffixes.size(); ++i)
			if (!a_entry.effective.textureSpecified[i] && a_entry.effective.textures[i].empty())
				a_entry.effective.textures[i] = ConventionTexture(a_entry, ConventionSuffixes[i]);
		for (size_t i = 0; i < a_entry.textures.size(); ++i) {
			try {
				a_entry.textures[i] = RequestTexture(NormalizeTexturePath(a_entry.effective.textures[i]));
			} catch (const std::exception& error) {
				a_entry.diagnostic += std::string(TextureLabels()[i]) + ": " + error.what() + " ";
			}
		}
		for (size_t i = 0; i < 2; ++i)
			if (a_entry.textures[i] && a_entry.textures[i]->prepared && a_entry.textures[i]->resource.reconstructNormal)
				a_entry.diagnostic += T("feature.skin.bc5_unorm_is_only_supported_for_detail_normals_without_a", "BC5 UNORM is only supported for detail normals without a mask.");
		if (a_entry.effective.textures[2].empty())
			a_entry.textures[2] = RequestTexture(settings.DetailTexture);
	} catch (const std::exception& e) {
		a_entry.effective = Resolve({}, settings.DefaultProfile);
		a_entry.diagnostic = e.what();
	}
	a_entry.revision = revision;
	a_entry.characterRevision = a_state.revision;
	a_entry.ready = true;
}

void Skin::Prepass()
{
	std::lock_guard lock(mutex);
	const auto characters = SkinCharacters::Get();
	RestoreBindings();
	const bool open = EditorWindow::GetSingleton()->open;
	if (editor.open != open) {
		// Drafts preview only while the editor is open.
		editor.open = open;
		if (!open)
			editor.previewWetness = -1;
		Invalidate();
	}
	characterRevision = characters->revision;
	for (auto& [geometry, entry] : geometries) {
		if (entry.actor && !SkinSurfaces::Belongs(geometry, entry.actor.get().get())) {
			entry.ready = false;
			continue;
		}
		if (!SkinMaterials::IsCompatible(entry.property.get())) {
			entry.ready = false;
			continue;
		}
		if (!entry.ready || entry.revision != revision || entry.characterRevision != characters->revision)
			Prepare(entry, *characters);
	}
	for (auto& [path, entry] : textures) {
		if (!entry->prepared) {
			entry->resource = SkinTextures::Load(path);
			entry->prepared = true;
		}
	}
	const auto frame = globals::state->frameCount;
	if (frame - lastPrune >= 120) {
		lastPrune = frame;
		std::erase_if(geometries, [frame, this](const auto& item) {
			return frame - item.second.frame > 600 &&
			       std::none_of(editor.surfaces.begin(), editor.surfaces.end(), [&](const auto& surface) { return surface.geometry.get() == item.first; });
		});
		std::erase_if(textures, [](const auto& item) { return item.second.use_count() == 1; });
	}
}

Skin::SkinData Skin::MakeData(const SkinMaterials::Material& a_material, bool a_head) const
{
	auto p = a_material.parameters;
	const auto fields = ParameterTable();
	for (size_t i = 0; i < fields.size(); ++i) {
		const auto& field = fields[i];
		auto& value = p.values[i];
		value = std::isfinite(value) ? std::clamp(value, field.minimum, field.maximum) : field.initial;
	}
	SkinData data{};
	data.skinParams = { p[Parameter::Roughness], p[Parameter::SecondaryRoughness], p[Parameter::SpecularTextureMultiplier], float(settings.EnableSkin) };
	data.skinParams2 = { p[Parameter::SecondarySpecularStrength], settings.ExtraSkinWetness, p[Parameter::Reflectance], p[Parameter::BaseColorMultiplier] };
	const float bodyTiling = a_head ? 1.0f : p[Parameter::BodyTilingMultiplier];
	data.skinDetailParams = { p[Parameter::DetailTiling] * bodyTiling, bodyTiling, p[Parameter::DetailStrength], float(p[Parameter::DetailEnabled] != 0) };
	data.sssParams = { p[Parameter::Transmission], p[Parameter::TransmissionDepth], p[Parameter::SSSAmount], p[Parameter::TransmissionEnabled] };
	data.fuzzParams = { p[Parameter::Fuzz], p[Parameter::FuzzRoughness], p[Parameter::FuzzF0], p[Parameter::ExtraEdgeRoughness] };
	data.physicalParams = { p[Parameter::PhysicalMainRoughnessMultiplier], p[Parameter::PhysicalSecondRoughnessMultiplier], p[Parameter::PhysicalSpecularStrength], p[Parameter::WetResponse] };
	data.wetParams = settings.WetParams;
	data.shadowParams = { p[Parameter::NormalShadowStrength], p[Parameter::NormalShadowLength], p[Parameter::NormalShadowHardness], p[Parameter::ContactShadowStrength] };
	if (settings.EnableSkin)
		data.eyeParams = { settings.EyelidShadow, settings.EyeSmoothNormal, 0, 0 };
	return data;
}

const Skin::SkinData& Skin::GetDefaultData(bool a_head)
{
	if (defaultDataRevision != revision) {
		const auto material = Resolve({}, settings.DefaultProfile);
		defaultData = { MakeData(material, false), MakeData(material, true) };
		defaultDataRevision = revision;
	}
	return defaultData[a_head];
}

Skin::SkinData Skin::GetCommonBufferData()
{
	std::lock_guard lock(mutex);
	return GetDefaultData(false);
}

Skin::FaceWeights Skin::GetFaceWeights(RE::BSGeometry* a_geometry)
{
	auto* userData = a_geometry ? a_geometry->GetUserData() : nullptr;
	if (!userData || !userData->IsActor())
		return {};

	const uint32_t formID = userData->formID;
	const uint32_t currentFrame = globals::state->frameCount;
	if (actorFaceWeightsMap.size() > 1024) {
		std::erase_if(actorFaceWeightsMap, [currentFrame](const auto& entry) {
			return currentFrame - entry.second.frameCount > 1;
		});
	}
	auto [it, inserted] = actorFaceWeightsMap.try_emplace(formID);
	auto& cached = it->second;
	if (!inserted && cached.frameCount == currentFrame)
		return cached.weights;
	cached.frameCount = currentFrame;
	cached.weights = {};

	auto* animation = static_cast<RE::Actor*>(userData)->GetFaceGenAnimationData();
	if (!animation)
		return cached.weights;

	using Keyframe = RE::BSFaceGenKeyframeMultiple;
	FaceWeights weights;
	{
		// The game thread animates these values; the lock is the one the engine itself takes.
		RE::BSSpinLockGuard locker(animation->lock);
		const auto read = [](const Keyframe& a_keyframe, uint32_t a_index) {
			if (!a_keyframe.values || a_index >= a_keyframe.count)
				return 0.0f;
			const float value = a_keyframe.values[a_index];
			return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.0f;
		};
		const auto expression = [&](uint32_t a_index) { return read(animation->expression3, a_index); };
		const auto modifier = [&](uint32_t a_index) { return read(animation->modifier3, a_index); };
		const auto phoneme = [&](uint32_t a_index) { return read(animation->phoneme3, a_index); };

		const float anger = std::max({ expression(Keyframe::DialogueAnger), expression(Keyframe::MoodAnger), expression(Keyframe::CombatAnger) });
		const float fear = std::max(expression(Keyframe::DialogueFear), expression(Keyframe::MoodFear));
		const float happy = std::max(expression(Keyframe::DialogueHappy), expression(Keyframe::MoodHappy));
		const float sad = std::max(expression(Keyframe::DialogueSad), expression(Keyframe::MoodSad));
		const float surprise = std::max(expression(Keyframe::DialogueSurprise), expression(Keyframe::MoodSurprise));
		const float puzzled = std::max(expression(Keyframe::DialoguePuzzled), expression(Keyframe::MoodPuzzled));
		const float disgusted = std::max(expression(Keyframe::DialogueDisgusted), expression(Keyframe::MoodDisgusted));
		const float shout = expression(Keyframe::CombatShout);

		// Expressions without a layer of their own borrow the nearest one, on both sides.
		const float raise = std::max(surprise, fear);
		const float furrow = std::max(anger, puzzled * 0.5f);
		weights.browRaiseLeft = std::max(modifier(Keyframe::BrowUpLeft), raise);
		weights.browRaiseRight = std::max(modifier(Keyframe::BrowUpRight), raise);
		weights.browFurrowLeft = std::max({ modifier(Keyframe::BrowDownLeft), modifier(Keyframe::BrowInLeft), furrow });
		weights.browFurrowRight = std::max({ modifier(Keyframe::BrowDownRight), modifier(Keyframe::BrowInRight), furrow });
		// The smile layer is baked from the happy expression itself, eyes included.
		weights.squintLeft = modifier(Keyframe::SquintLeft);
		weights.squintRight = modifier(Keyframe::SquintRight);
		weights.blinkLeft = modifier(Keyframe::BlinkLeft);
		weights.blinkRight = modifier(Keyframe::BlinkRight);
		weights.smile = happy;
		weights.snarl = std::max(disgusted, anger);
		weights.shout = shout;
		weights.sad = sad;
		for (uint32_t i = 0; i < std::size(weights.phonemes); ++i)
			weights.phonemes[i] = phoneme(i);
	}

	cached.weights = weights;
	if (userData->IsPlayerRef())
		playerFaceWeights = weights;
	return weights;
}

void Skin::RestoreBindings()
{
	std::lock_guard lock(mutex);
	if (samplerBound) {
		auto* sampler = savedSampler.get();
		globals::d3d::context->PSSetSamplers(15, 1, &sampler);
		savedSampler = nullptr;
		samplerBound = false;
	}
	if (wrinklesBound) {
		auto* view = savedWrinkleSlot.get();
		globals::d3d::context->PSSetShaderResources(kWrinkleSlot, 1, &view);
		savedWrinkleSlot = nullptr;
		wrinklesBound = false;
	}
}

void Skin::BSLightingShader_SetupGeometry(RE::BSRenderPass* a_pass)
{
	std::lock_guard lock(mutex);
	RestoreBindings();
	pendingViews = {};
	pendingSubsurface = nullptr;
	pendingWrinkles = nullptr;
	currentWetness = { 0, 0, 0, 0 };
	texturesDirty = true;
	if (!PerGeometryCB)
		return;
	PerGeometryData data{};
	data.profile = GetDefaultData(false);
	data.profile.skinParams.w = 0;
	if (a_pass && a_pass->geometry && !SkinSurfaces::IsRaceMenuOverlay(a_pass->geometry, a_pass->shaderProperty)) {
		// GetWetness walks the parent chain to find the actor; skip statics, which are never skinned.
		if (a_pass->shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kSkinned)) {
			const bool gear = settings.GearWetness && SkinMaterials::IsGear(a_pass->shaderProperty);
			data.skinPerGeometry = GetWetness(a_pass->geometry, gear);
			if (gear && (data.skinPerGeometry.y > 0.0f || data.skinPerGeometry.w > 0.0f))
				data.gearParams = { settings.GearDarkening, settings.GearGloss, kGearPatchScale, 1.0f };
		}
		// Eyes read the blink and squint weights to move their eyelid shadow.
		if (settings.EnableSkin && settings.EyelidShadow > 0 && a_pass->shaderProperty && a_pass->shaderProperty->material &&
			a_pass->shaderProperty->material->GetFeature() == RE::BSShaderMaterial::Feature::kEye) {
			const auto face = GetFaceWeights(a_pass->geometry);
			std::memcpy(data.faceWeights, &face, sizeof(face));
		}
		if (SkinMaterials::IsCompatible(a_pass->shaderProperty)) {
			auto* material = static_cast<const RE::BSLightingShaderMaterialBase*>(a_pass->shaderProperty->material);
			const RE::NiSourceTexture* subsurface = nullptr;
			if (material->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGen)
				subsurface = static_cast<const RE::BSLightingShaderMaterialFacegen*>(material)->subsurfaceTexture.get();
			if (!subsurface || !subsurface->rendererTexture)
				subsurface = material->rimSoftLightingTexture.get();
			if (subsurface && subsurface->rendererTexture)
				pendingSubsurface = REX::W32::AsReal(subsurface->rendererTexture->resourceView);
			else if (const auto black = globals::game::graphicsState->GetRuntimeData().defaultTextureBlack; black && black->rendererTexture)
				pendingSubsurface = REX::W32::AsReal(black->rendererTexture->resourceView);
			auto& entry = Observe(a_pass->geometry, a_pass->shaderProperty);
			data.condition = GetCondition(a_pass->geometry);
			data.condition.w = entry.extremity;
			data.profile = GetDefaultData(entry.head);
			data.profile.skinDetailParams.w = 0;
			// Wrinkles fade out over the last quarter of their distance, creases over the last quarter of 40% of it.
			float wrinkleFade = 0, creaseFade = 0;
			if (entry.head && entry.wrinkles) {
				const float distance = a_pass->geometry->worldBound.center.GetDistance(Util::GetEyePosition());
				const auto fade = [distance](float a_end) { return a_end > 0 ? std::clamp((a_end - distance) / (a_end * 0.25f), 0.0f, 1.0f) : 0.0f; };
				wrinkleFade = fade(settings.WrinkleDistance);
				creaseFade = fade(settings.WrinkleDistance * 0.4f);
			}
			const bool faceDebug = debugExpressionWeights || debugWrinkleNormals || debugCreases;
			if (entry.head && (wrinkleFade > 0 || faceDebug)) {
				const auto face = GetFaceWeights(a_pass->geometry);
				std::memcpy(data.faceWeights, &face, sizeof(face));
				data.debugParams.x = debugCreases ? 3.0f : debugWrinkleNormals ? 2.0f : debugExpressionWeights ? 1.0f : 0.0f;
				// The vertex count ties the map to this shape: other head parts under the same node have their own.
				if (const auto& wrinkles = entry.wrinkles; settings.EnableWrinkles && wrinkles && wrinkles->done && wrinkles->valid &&
														   wrinkles->vertexCount == entry.vertexCount) {
					pendingWrinkles = wrinkles->view.get();
					// Strengths come from the character's resolved material once it is prepared, the common settings until then.
					const bool prepared = entry.ready && entry.revision == revision && entry.characterRevision == characterRevision;
					const auto& strengths = prepared ? entry.effective.parameters : settings.DefaultProfile;
					data.wrinkleParams = { strengths[Parameter::WrinkleStrength] * wrinkleFade, strengths[Parameter::CreaseStrength] * creaseFade, settings.CreaseDensity, 0 };
					data.debugParams.y = strengths[Parameter::BloodFlow] * wrinkleFade;
				}
			}
			// Bodies use the wrinkle slot for their body map: a shape is a head or a body, never both.
			if (const auto& frames = entry.frames; !entry.head && frames && frames->done && frames->valid) {
				const bool correct = settings.ShapeCorrection && frames->corrected;
				if (correct || settings.ProjectedDetail) {
					pendingWrinkles = frames->view.get();
					// A negative scale binds the map without projecting detail from it.
					data.wrinkleParams = { correct ? 1.0f : 0.0f, 0, 0, (settings.ProjectedDetail ? 1.0f : -1.0f) / SkinFrames::UnitsPerUV };
					if (debugMeshPositions && settings.ProjectedDetail)
						data.debugParams.x = 4;
					if (debugShapeCorrection && correct)
						data.debugParams.x = 5;
				}
			}
			if (entry.ready && entry.revision == revision && entry.characterRevision == characterRevision) {
				data.profile = MakeData(entry.effective, entry.head);
				for (size_t i = 0; i < entry.textures.size(); ++i) {
					if (entry.textures[i] && (i == 2 || !entry.textures[i]->resource.reconstructNormal))
						pendingViews[i] = entry.textures[i]->resource.view;
				}
				data.materialFlags = { float(bool(pendingViews[0])), float(bool(pendingViews[1])),
					float(entry.textures[2] && entry.textures[2]->resource.reconstructNormal), float(entry.thickness) };
				if (!pendingViews[2])
					data.profile.skinDetailParams.w = 0;
				if (editor.open && editor.previewWetness >= 0 &&
					((!editor.draftKey.empty() && (entry.activeKey == editor.draftKey || entry.diffuseKey == editor.draftKey || entry.normalKey == editor.draftKey)) ||
						(!entry.target.empty() && entry.target == editor.draftTarget.key)))
					data.skinPerGeometry = { editor.previewWetness, 0, 0, 0 };
			}
		}
	}
	currentWetness = data.skinPerGeometry;
	if (!perGeometryUploaded || std::memcmp(&data, &uploadedPerGeometryData, sizeof(data)) != 0) {
		PerGeometryCB->Update(data);
		uploadedPerGeometryData = data;
		perGeometryUploaded = true;
	}
	ID3D11Buffer* buffer = PerGeometryCB->CB();
	globals::d3d::context->PSSetConstantBuffers(7, 1, &buffer);
}

void Skin::SetShaderResources(ID3D11DeviceContext* a_context)
{
	std::lock_guard lock(mutex);
	if (!texturesDirty)
		return;
	constexpr std::array<UINT, 3> slots{ 71, 74, 72 };
	for (size_t i = 0; i < slots.size(); ++i) {
		auto* view = pendingViews[i].get();
		a_context->PSSetShaderResources(slots[i], 1, &view);
	}
	a_context->PSSetShaderResources(99, 1, &pendingSubsurface);
	// The wrinkle slot is shared (kWrinkleSlot), so it is bound only for a draw that reads it and its view is
	// put back after the draw. Skin.hlsli reads it only when skinWrinkleParams says a map is bound.
	if (pendingWrinkles) {
		a_context->PSGetShaderResources(kWrinkleSlot, 1, savedWrinkleSlot.put());
		a_context->PSSetShaderResources(kWrinkleSlot, 1, &pendingWrinkles);
		wrinklesBound = true;
	}
	if (pendingViews[2] && detailSampler) {
		a_context->PSGetSamplers(15, 1, savedSampler.put());
		auto* sampler = detailSampler.get();
		a_context->PSSetSamplers(15, 1, &sampler);
		samplerBound = true;
	}
	texturesDirty = false;
}

void Skin::Hooks::SetupGeometry::thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_flags)
{
	globals::features::skin.BSLightingShader_SetupGeometry(a_pass);
	func(a_shader, a_pass, a_flags);
}

void Skin::Hooks::RestoreGeometry::thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_flags)
{
	globals::features::skin.RestoreBindings();
	func(a_shader, a_pass, a_flags);
}
