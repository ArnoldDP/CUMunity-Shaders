#pragma once

#include "SoftBody/Bodies.h"

/// Soft skin on nude bodies: hands and limbs press dents into it, the skin around a dent bulges, and breasts, butt, belly
/// and thighs swing. A sparse cage of nodes on the skin is solved on the CPU (SoftBody/Cage.h). The vertex shaders only
/// blend the nodes around each vertex (Common/SoftBody.hlsli), so no mesh is written and every pass draws the same shape.
struct SoftBody : public Feature
{
	virtual inline std::string GetName() override { return "Soft Body"; }
	virtual inline std::string GetShortName() override { return "SoftBody"; }
	/// Its settings were saved under this name in test builds.
	virtual LegacyNames GetLegacyNames() const override { return { "Soft Skin", "SoftSkin" }; }
	virtual inline std::string_view GetCategory() const override { return FeatureCategories::kCharacters; }
	virtual inline std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Nude bodies get soft skin that dents where hands press it and swings with movement.",
			{
				"Hands and limbs press smooth dents, and the skin around them bulges",
				"Breasts, butt, belly and thighs swing with the body",
				"Solved on the CPU only where something touches, with no change to the body's own mesh",
			}
		};
	}

	virtual void RestoreDefaultSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	virtual void DrawDebugSection() override;

	virtual void DataLoaded() override;
	virtual void GameReset() override;

	struct Settings
	{
		bool Enabled = false;          ///< Off until switched on, while the feature is in alpha.
		int MaxBodies = 4;             ///< Bodies simulated at once: the player first, then nearest.
		float Range = 1500.0f;         ///< Game units from the camera within which a body is taken up.
		bool Contact = true;           ///< Hands, limbs and other actors press the skin.
		bool OwnHands = true;          ///< An actor's own hands press their own skin.
		float Bulge = 0.8f;            ///< Share of the pressed-in volume that comes back around a dent.
		float Release = 0.1f;          ///< Seconds for a dent to ease out.
		bool Breasts = true;           ///< Swing the breast bones, in place of CBPC or SMP.
		float BreastTravel = 1.0f;     ///< How far the breasts may swing, against the default.
		float BreastStiffness = 1.0f;  ///< How fast they swing back, against the default.
		float BreastDamping = 1.0f;    ///< How soon they settle, against the default.
		float Sway = 1.0f;             ///< How far butt, belly and thighs swing, against the default.
		float JiggleShape = 1.0f;      ///< How much a swing stretches, squashes and trails the skin, against the default.
		float FitToBody = 1.0f;        ///< 0 moves every body alike, 1 as its own size and shape call for.
		float Strength = 1.0f;         ///< How far everything swings, against the default.
	} settings;

private:
	struct Hooks;

	void Clamp();
	void Update();

	SkinCage::Bodies bodies;
	bool hooked = false;
};
