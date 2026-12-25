#pragma once

// port of faster shadows by asciimov (mit)

namespace SunCascades
{
	void Install(bool a_firstRegistrationHooked);
	void Reset();
	void Record(RE::NiAVObject* a_object);
	bool Installed();
	/** @brief True while a kept cascade's passes run through the engine without drawing. */
	bool Draining();
}
