#pragma once

// The GPU soft body (docs: the XPBD plan). Milestone 1, step 1: find where a body's skinned shapes keep their
// vertices on the GPU and how they're laid out, before anything is swapped
namespace GpuSoftBody
{
	// logs every skinned shape of the actor: its partitions, their GPU buffers and the vertex layout.
	// Runs on the main thread (queued); a_done gets a one-line summary for the menu
	void Probe(RE::Actor* a_actor, std::function<void(std::string)> a_done);

	// steps 2-4: the actor's 3BA body and vagina drawn from our own GPU copy of their vertices (refreshed from the
	// game's every frame, so morphs still apply). a_mode 1 swells every vertex out a unit (the copy is what's drawn);
	// 2 presses the body in under the actor's own hands through inverse skinning (world-space pushes land where
	// they should). Null actor: the original buffers back
	void Swap(RE::Actor* a_actor, int a_mode);
	bool Swapped();
	// how many bodies are held now, for the readout
	int BodyCount();
	/// The bone springs (XPBD mode) as last stepped, for the Debug section.
	struct SpringStats
	{
		int   uploads{ 0 };     ///< shapes whose bones were uploaded last frame
		int   wanted{ 0 };      ///< of them, with the XPBD solver picked
		int   ran{ 0 };         ///< of them, whose XPBD solve ran the frame before (the springs step only then)
		int   bones{ 0 };       ///< breast, butt and belly bones on a spring
		float offset{ 0.0f };   ///< the largest offset of one now (game units)
		float peak{ 0.0f };     ///< and the largest seen, decaying over a few seconds
		float boneSpeed{ 0.0f };  ///< the fastest such bone now (units/s): what drives them
	};
	SpringStats LastSpringStats();
	// once a frame, at Present: menu requests, and keeping hold of the actor's shapes as they're rebuilt or unloaded
	void OnPresent();
	// the shader hooks (installed at data loaded): a swapped shape's copy is brought up to date just before its
	// first draw of the frame
	void Install();
	// this actor's flesh is a soft body now: its spring bones are worked out but not written, the cage carries them
	bool HasCage(RE::Actor* a_actor);
	void BeforeDraw(RE::BSGeometry* a_geom);
	// a save is loading or a new game starting: the bodies are torn down with the old world, so ours are dropped
	// without touching them
	void Forget();
	// OBody gave the actor a preset (its morphs applied or on their way): a held body builds its cage again once its shape holds still
	void Reshaped(RE::Actor* a_actor);

	// the body builds running in the background (cage, then the flesh's modes), for the HUD's bar: how many, which
	// stage the latest is at (0 the cage, 1 the modes) and how long since the first of them began
	struct Building
	{
		int    count{ 0 };
		int    stage{ 0 };
		double seconds{ 0.0 };
	};
	Building Progress();
}
