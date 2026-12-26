#pragma once

#include "I18n/I18n.h"
#include "Skin/Editor/Files.h"
#include "Skin/Editor/ResourceBrowser.h"
#include "Skin/Editor/TextureTools.h"
#include "Skin/Material/Library.h"
#include "Skin/Persistence/Characters.h"
#include "Skin/Runtime/Surfaces.h"
#include "Skin/Runtime/Textures.h"
#include "Skin/Runtime/Frames.h"
#include "Skin/Runtime/Wrinkles.h"

#include <mutex>

struct Skin : Feature
{
	static Skin* GetSingleton()
	{
		static Skin singleton;
		return &singleton;
	}
	std::string GetName() override { return "Advanced Skin"; }
	std::string GetDisplayName() override { return T("feature.skin.name", "Advanced Skin"); }
	std::string GetShortName() override { return "Skin"; }
	std::string_view GetShaderDefineName() override { return "CS_SKIN"; }
	std::string_view GetCategory() const override { return FeatureCategories::kCharacters; }
	std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.skin.summary_texture_materials", "Physically based skin whose materials follow the skin texture, with file-based character adjustments shared across saves."),
			{ T("feature.skin.roughness_fuzz_and_reflectance_controls", "Roughness, fuzz and reflectance controls"), T("feature.skin.detail_normals_with_a_main_uv_region_mask", "Detail normals with a main-UV region mask"),
				T("feature.skin.independent_transmission_and_post_process_sss_strength", "Independent transmission and post-process SSS strength"), T("feature.skin.summary_editor", "In-game material editor with live preview") } };
	}
	bool HasShaderDefine(RE::BSShader::Type a_type) override { return a_type == RE::BSShader::Type::Lighting; }
	void RestoreDefaultSettings() override;
	void DrawSettings() override;
	bool HasDebugSection() const override { return true; }
	void DrawDebugSection() override;
	void LoadSettings(json& a_json) override;
	void SaveSettings(json& a_json) override;
	void Prepass() override;
	void PostPostLoad() override;
	void SetupResources() override;
	void DataLoaded() override;
	void GameReset() override;
	void DrawMaterialEditor();
	/// Page header subtitle and right-aligned page actions, drawn by the CS Editor beside the page title.
	std::string GetEditorSubtitle();
	void DrawEditorPageActions();
	void SetShaderResources(ID3D11DeviceContext* a_context);
	void BSLightingShader_SetupGeometry(RE::BSRenderPass* a_pass);
	/// Puts back the detail sampler and wrinkle-slot view that the last skin draw replaced.
	void RestoreBindings();

	/**
	 * @brief Pixel shader slot of the wrinkle map, or a body's mesh position map (Skin::TexSkinWrinkles).
	 * Every slot is taken by some feature, so this one is shared: no Lighting permutation that can draw skin
	 * declares it (Landscape Seams reads it on landscape only). Mirrors Skin/Skin.hlsli.
	 */
	static constexpr uint32_t kWrinkleSlot = 120;

	struct ExternalWetness
	{
		float sweat = 0.0f;
		float wet = 0.0f;
	};
	std::mutex externalWetnessLock;
	std::unordered_map<uint32_t, ExternalWetness> externalWetnessMap;
	void SetExternalWetness(uint32_t a_formID, float a_sweat, float a_wet);
	void ClearExternalWetness(uint32_t a_formID);

	/// How an actor's skin is affected by exertion, blood loss or cold, each 0-1. Set by other mods.
	struct SkinCondition
	{
		float flush = 0.0f;      ///< Blood in the skin: exertion, heat, embarrassment.
		float pallor = 0.0f;     ///< Blood drained from the skin: injury, fear, illness.
		float frostbite = 0.0f;  ///< Cold damage, starting at the thinnest skin.
	};
	struct ActorConditionCacheEntry
	{
		SkinCondition value;  ///< Eased towards what was set.
		uint32_t frameCount = 0;
	};
	std::mutex externalConditionLock;
	std::unordered_map<uint32_t, SkinCondition> externalConditionMap;  ///< By actor form ID; guarded by the lock.
	std::unordered_map<uint32_t, ActorConditionCacheEntry> actorConditionMap;  ///< Render thread only.
	/// Sets an actor's skin condition, each amount 0-1. All zero clears it. Any thread.
	void SetExternalCondition(uint32_t a_formID, float a_flush, float a_pallor, float a_frostbite);
	/// Returns an actor's skin to normal. Any thread.
	void ClearExternalCondition(uint32_t a_formID);
	/// The eased condition of the actor that owns a shape: x flush, y pallor, z frostbite. Render thread only.
	float4 GetCondition(RE::BSGeometry* a_geometry);
	/// Registers the BottledShaders script's native functions.
	static bool RegisterPapyrus(RE::BSScript::IVirtualMachine* a_vm);
	float debugCondition[3]{};  ///< Not saved: flush, pallor and frostbite applied to every actor, to preview them.
	float4 currentWetness{ 0, 0, 0, 0 };

	struct Settings
	{
		bool EnableSkin = false;
		SkinMaterials::Parameters DefaultProfile;
		std::string DetailTexture = "Data/Shaders/Skin/skin_detail_n.dds";
		float ExtraSkinWetness = 0.0f;
		float WetFadeTime = 10.0f;
		float StartSweat = 0.75f;
		float FullSweat = 0.15f;
		float4 WetParams{ 512.0f, 0.7f, 10.0f, 4.0f };
		bool GearWetness = true;      ///< Clothing, armour and hair soak in rain and water, then dry.
		float GearSoakTime = 30.0f;   ///< Seconds of steady rain until gear is soaked.
		float GearDryTime = 120.0f;   ///< Seconds soaked gear takes to dry.
		float GearDarkening = 1.5f;   ///< How much soaked gear darkens.
		float GearGloss = 0.55f;      ///< Sheen of the water film on soaked gear.
		/// Mod folder that receives material files saved by the editor; empty means the game's Data folder.
		std::string MaterialOutputFolder;
		float EyelidShadow = 0.6f;    ///< How much the lids darken the eyeball towards its upper and lower edge.
		float EyeSmoothNormal = 1.0f; ///< 0 lights eyes with their mesh and normal map, 1 with a perfect sphere around the eye centre.
		bool ShapeCorrection = true;  ///< Body normal maps are turned to fit the shape of the mesh they are drawn on.
		bool ProjectedDetail = true;  ///< Detail normals on bodies with model-space normal maps are projected from the mesh, not from UVs.
		bool EnableWrinkles = true;
		float CreaseDensity = 100.0f;     ///< Crease lines per unit of UV.
		float WrinkleDistance = 1500.0f;  ///< Game units from the camera at which wrinkles have faded out.
	} settings;

	struct alignas(16) SkinData
	{
		float4 skinParams;
		float4 skinParams2;
		float4 skinDetailParams;
		float4 sssParams;
		float4 fuzzParams;
		float4 physicalParams;
		float4 wetParams;
		float4 shadowParams;
		float4 eyeParams;  ///< Eyes only, from the common settings. x: eyelid shadow strength; y: how far shading uses the smooth eyeball normal.
	};
	struct alignas(16) PerGeometryData
	{
		float4 skinPerGeometry;
		float4 materialFlags;
		SkinData profile;
		float4 faceWeights[7];  ///< Head only: `FaceWeights`, one value per wrinkle layer.
		float4 debugParams;    ///< x: debug view (1 face weights, 2 wrinkle normal change, 3 crease amount, 4 mesh position, 5 shape correction); y: expression blood flow strength, heads only.
		float4 condition;      ///< The actor's skin condition: x flush, y pallor, z frostbite, each 0-1.
		float4 wrinkleParams;  ///< Heads: x wrinkle strength, 0 without a wrinkle map; y crease strength; z crease density. Bodies with a body map: x shape correction strength; w detail tiles per mesh unit and UV tile.
		float4 gearParams;     ///< Darkening, gloss, patch noise scale, enabled.
	};
	static_assert(sizeof(SkinData) == 144);
	static_assert(sizeof(PerGeometryData) == 352);

	/// Facial animation reduced to one weight per wrinkle layer, each 0-1, in `SkinWrinkles` layer order.
	struct FaceWeights
	{
		float browRaiseLeft = 0, browRaiseRight = 0, browFurrowLeft = 0, browFurrowRight = 0;
		float squintLeft = 0, squintRight = 0, blinkLeft = 0, blinkRight = 0;
		float smile = 0, snarl = 0, shout = 0, sad = 0;
		float phonemes[16]{};  ///< Lip sync, in the engine's phoneme order.
	};
	static_assert(sizeof(FaceWeights) == SkinWrinkles::LayerCount * sizeof(float));
	static_assert(sizeof(FaceWeights) == sizeof(PerGeometryData::faceWeights));
	SkinData GetCommonBufferData();

	enum class Layer
	{
		Material,          ///< The texture material file shared by everyone showing the texture.
		CharacterAll,      ///< Scalars applied to every skin surface of one character.
		CharacterMaterial  ///< Changes applied to one character while it shows one texture.
	};
	/// Where the value a control shows comes from, relative to the layer being edited.
	struct Provenance
	{
		bool own = false;                    ///< This layer sets it.
		std::optional<Layer> overriddenBy;   ///< A higher layer of the selected character sets it too.
		std::optional<Layer> inheritedFrom;  ///< Lower layer supplying it; empty for the common settings.
	};

private:
	struct TextureEntry
	{
		SkinTextures::Resource resource;
		bool prepared = false;
	};
	struct GeometryEntry
	{
		RE::NiPointer<RE::BSGeometry> geometry;
		RE::NiPointer<RE::BSShaderProperty> property;
		const RE::BSShaderMaterial* materialPointer = nullptr;
		const RE::BSTextureSet* textureSet = nullptr;
		const RE::NiSourceTexture* diffuse = nullptr;
		const RE::NiSourceTexture* normal = nullptr;
		RE::NiAVObject* parent = nullptr;
		RE::ActorHandle actor;
		std::string target;  ///< `SkinCharacters::Target::key` of the owner; empty when it has none.
		std::string diffuseKey;
		std::string normalKey;
		std::string specularKey;
		std::string activeKey;
		SkinMaterials::Material effective;
		std::array<std::shared_ptr<TextureEntry>, SkinMaterials::TextureCount> textures;
		std::string diagnostic;
		std::shared_ptr<SkinWrinkles::Entry> wrinkles;  ///< Head with model-space normals only.
		std::shared_ptr<SkinFrames::Entry> frames;      ///< Body shape with model-space normals only.
		std::shared_ptr<SkinFrames::Entry> nextFrames;  ///< Being baked after the shape changed; replaces frames when done.
		uint64_t shapeFingerprint = 0;                  ///< SkinFrames::Fingerprint when the map was last requested.
		uint32_t vertexCount = 0;
		uint32_t frame = 0;
		uint64_t revision = 0;
		uint64_t characterRevision = 0;
		bool ready = false;
		bool head = false;
		float extremity = 0;  ///< How exposed the shape's skin is to cold when it has no subsurface map: hands and feet 1, else 0. Feeds frostbite only.
		bool thickness = false;
	};
	struct ActorWetnessCacheEntry
	{
		float4 wetness{ 0, 0, 0, 0 };
		float4 output{ 0, 0, 0, 0 };
		float externalSweat = 0.0f;
		float externalWet = 0.0f;
		uint32_t frameCount = 0;
		float4 gearOutput{ 0, 0, 0, 0 };
		double clock = 0.0;
		float soak = 0.0f;
		float gearWater = 0.0f;
		float gearDepth = 0.0f;
		float skyTimer = 0.0f;
		bool openSky = false;
		bool skyKnown = false;
	};
	struct GearWeather
	{
		uint32_t frame = UINT32_MAX;
		uint32_t picks = 0;
		float rain = 0.0f;
		float wetness = 0.0f;
		double clock = 0.0;
	};
	struct Editor
	{
		struct Surface
		{
			RE::NiPointer<RE::BSGeometry> geometry;
			std::string diffuseKey;
			std::string normalKey;
			SkinSurfaces::Description description;
		};
		struct Draft
		{
			SkinMaterials::Changes material;
			SkinCharacters::Customization character;
			bool operator==(const Draft&) const = default;
		};
		enum class Source
		{
			None,
			Player,
			Console
		};
		Layer layer = Layer::Material;
		int section = 0;
		Source source = Source::None;
		RE::ActorHandle actor;
		std::string actorName;
		std::vector<Surface> surfaces;
		uint32_t lastRefresh = 0;
		std::string filter;
		std::string key;  ///< Selected skin texture; the material draft always belongs to it.
		std::string draftKey;
		SkinMaterials::Changes material, materialBaseline;
		std::string fingerprintWarning;
		bool recordFingerprint = true;
		SkinCharacters::Target draftTarget;
		SkinCharacters::Customization character, characterBaseline;
		std::vector<Draft> undo, redo;
		SkinEditor::TextureTools tools;
		SkinEditor::ResourceBrowser browser;
		std::string toolsOutput;  ///< Resource path the texture tools write to.
		bool toolsWindow = false;
		SkinTextures::Resource thumbnail;
		std::string thumbnailKey;
		std::string generatedDDS;
		bool generatedDetail = false;
		bool open = false;
		bool discardConfirmed = false;
		std::function<void()> pendingAction;
		bool clearRequested = false;
		bool showProblems = false;
		bool editGesture = false;
		float previewWetness = -1.0f;
		int channel = 0;
		int texturePreview = 0;
		int textureRoleFilter = 0;
	};
	std::recursive_mutex mutex;
	std::unordered_map<RE::BSGeometry*, GeometryEntry> geometries;
	std::unordered_map<std::string, std::shared_ptr<TextureEntry>> textures;
	std::unordered_map<std::string, SkinLibrary::Pointer> library;
	std::unordered_map<std::string, bool> conventionResources;
	static constexpr std::array<std::string_view, 2> ConventionSuffixes{ "_rfaos.dds", "_wet.dds" };
	std::unordered_map<uint32_t, ActorWetnessCacheEntry> actorWetnessMap;
	GearWeather gearWeather;
	std::array<winrt::com_ptr<ID3D11ShaderResourceView>, SkinMaterials::TextureCount> pendingViews;
	ID3D11ShaderResourceView* pendingSubsurface = nullptr;
	ID3D11ShaderResourceView* pendingWrinkles = nullptr;
	winrt::com_ptr<ID3D11SamplerState> detailSampler;
	winrt::com_ptr<ID3D11SamplerState> savedSampler;
	bool samplerBound = false;
	winrt::com_ptr<ID3D11ShaderResourceView> savedWrinkleSlot;
	bool wrinklesBound = false;
	eastl::unique_ptr<ConstantBuffer> PerGeometryCB;
	PerGeometryData uploadedPerGeometryData{};
	bool perGeometryUploaded = false;
	Editor editor;
	uint64_t revision = 1;
	uint64_t characterRevision = 0;
	std::array<SkinData, 2> defaultData{};  ///< Body and head.
	uint64_t defaultDataRevision = 0;
	bool texturesDirty = false;
	uint32_t lastPrune = 0;

	void Invalidate(bool a_resources = false);
	std::shared_ptr<TextureEntry> RequestTexture(const std::string& a_path);
	SkinLibrary::Pointer FindMaterial(const std::string& a_key);
	std::string ConventionTexture(const GeometryEntry& a_entry, std::string_view a_suffix);
	SkinMaterials::Material BaseMaterial(const std::string& a_key);
	bool HasMaterialOverride(const std::string& a_key);
	bool HasOverride(const std::string& a_key, const SkinCharacters::Customization* a_customization);
	std::string ResolveActiveKey(const std::string& a_diffuseKey, const std::string& a_normalKey, const SkinCharacters::Customization* a_customization);
	const SkinCharacters::Customization* EditorCustomization() const;
	const SkinCharacters::Customization* FindCustomization(const std::string& a_target, const SkinCharacters::State& a_state) const;
	SkinMaterials::Material Compose(const std::string& a_key, const SkinCharacters::Customization* a_customization, Layer a_upTo);
	void Prepare(GeometryEntry& a_entry, const SkinCharacters::State& a_state);
	SkinData MakeData(const SkinMaterials::Material& a_material, bool a_head) const;
	/** @brief Common settings as shader data, rebuilt when `revision` moves on. */
	const SkinData& GetDefaultData(bool a_head);
	GeometryEntry& Observe(RE::BSGeometry* a_geometry, RE::BSShaderProperty* a_property);

	// Editor
	bool EditorDirty() const;
	bool MaterialDirty() const;
	bool CharacterDirty() const;
	bool LayerDirty(Layer a_layer) const;
	bool LayerAvailable(Layer a_layer) const;
	const char* LayerLabel(Layer a_layer) const;
	void Notify(const std::string& a_message, bool a_error = false) const;
	void ChangeEditor(bool a_discards, std::function<void()> a_action);
	void SelectActor(RE::Actor* a_actor, Editor::Source a_source);
	void RefreshSurfaces();
	void SelectKey(const std::string& a_key);
	void LoadMaterialDraft(const std::string& a_key, bool a_clearHistory = true);
	void SaveMaterial(const std::filesystem::path& a_root);
	std::filesystem::path OutputRoot() const;
	void SaveCharacter();
	void SaveLayer();
	void RevertLayer();
	void ClearLayer();
	void ReloadResources();
	void PushUndo(const Editor::Draft& a_before);
	void Undo();
	void Redo();
	SkinMaterials::Changes* LayerChanges(Layer a_layer, bool a_create = false);
	SkinMaterials::Material InheritedMaterial(Layer a_layer);
	Provenance ParameterProvenance(size_t a_parameter, Layer a_layer) const;
	Provenance TextureProvenance(size_t a_texture, Layer a_layer) const;
	void DrawTargetBar();
	void DrawProblems();
	void DrawTextureList();
	void DrawTexturePanel();
	void DrawTextureHeader();
	void DrawLayerStack();
	void DrawLayerToolbar();
	void DrawLayerNote();
	void DrawMaterialControls();
	void DrawParameters(SkinMaterials::Changes& a_changes, const SkinMaterials::Material& a_inherited);
	void DrawTextureInputs(SkinMaterials::Changes& a_changes, const SkinMaterials::Material& a_inherited);
	void DrawTextureChannels(const SkinMaterials::Material& a_material);
	void DrawTextureTools();
	void DrawEditorDialogs();
	void DrawGlobalSettings();
	float GetWaterHeight(const RE::TESObjectREFR* a_ref, const RE::NiPoint3& a_pos);
	float4 GetWetness(RE::BSGeometry* a_geometry, bool a_gear = false);
	void UpdateGearWetness(RE::Actor* a_actor, ActorWetnessCacheEntry& a_entry, bool a_inWater, float a_depth, float a_positionZ);
	/// Reads the owning actor's final expression, modifier and phoneme values; cached per actor per frame.
	FaceWeights GetFaceWeights(RE::BSGeometry* a_geometry);
	struct FaceWeightsCacheEntry
	{
		FaceWeights weights;
		uint32_t frameCount = 0;
	};
	std::unordered_map<uint32_t, FaceWeightsCacheEntry> actorFaceWeightsMap;
	FaceWeights playerFaceWeights;        ///< Last values read for the player, for the debug readout.
	bool debugExpressionWeights = false;  ///< Not saved: tints heads by their face weights.
	bool debugWrinkleNormals = false;     ///< Not saved: shows how far wrinkles turn each head normal.
	bool debugCreases = false;            ///< Not saved: shows how strongly each head pixel is creasing.
	bool debugShapeCorrection = false;    ///< Not saved: shows how far each body pixel's normal is turned to fit the mesh.
	bool debugMeshPositions = false;      ///< Not saved: shows the baked mesh position on bodies that have a map.
	struct Hooks
	{
		struct SetupGeometry
		{
			static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_flags);
			static inline REL::Relocation<decltype(thunk)> func;
		};
		struct RestoreGeometry
		{
			static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_flags);
			static inline REL::Relocation<decltype(thunk)> func;
		};
	};
};
