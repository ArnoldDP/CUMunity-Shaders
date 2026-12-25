#pragma once

/// Bounds of the Neural Rendering model raster relative to the colour region it processes, per axis.
/// Shared by the backend that sizes the raster and the settings that offer it.
namespace NeuralRenderingModelScale
{
	inline constexpr float kMinimum = 0.25f;
	/// Above 1 the scene is enlarged for the model, which then treats smaller, more distant subjects the way it
	/// treats close ones at 1. Cost grows with the area: 1.25 is about 1.6 times, 2 is four times. Two is also
	/// where one bilinear read of the answer still averages a pixel's whole footprint on the model raster.
	inline constexpr float kMaximum = 2.0f;
}
