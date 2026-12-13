#include "WorldCamera.h"

#include "Globals.h"

namespace Util
{
	bool GetWorldCameraData(WorldCameraData& a_out)
	{
		auto* graphicsState = globals::game::graphicsState;
		if (!RE::Main::WorldRootNode() || !graphicsState)
			return false;
		const auto* camera = RE::Main::WorldRootCamera();
		if (!camera)
			return false;

		auto* entry = graphicsState->FindCameraDataCache(camera, true);
		if (!entry)
			entry = graphicsState->FindCameraDataCache(camera, false);
		const auto* view = entry ? entry->GetViewData() : nullptr;
		const auto* posAdjust = entry ? entry->GetPosAdjust() : nullptr;
		if (!view || !posAdjust)
			return false;

		a_out.posAdjust = *posAdjust;
		a_out.viewProj = view->viewProjMat.Transpose();
		return true;
	}
}
