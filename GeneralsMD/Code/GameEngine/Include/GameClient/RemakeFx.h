/*
**	Remake effects: the link between the FX lists of the game data and the effect runtime of the renderer (W3DRemakeFx.cpp).
**
**	A mod pack may hold effect recipes (Data\VFX, see docs/REMAKE_EFFECTS.md) bound to FX lists by name. When such an FX list is played, the
**	runtime plays the recipe and says which kinds of nuggets of the list it stands in for; the others (sounds above all) are played as
**	always. Nothing here touches game logic: FX lists are client side only, and their timing comes from the code that plays them.
**
**	The runtime registers itself here, so this header is all the game engine library needs to know (as with Shockwave.h).
*/

#pragma once

#include "Lib/BaseType.h"

class Matrix3D;

// A particle system the runtime follows (ParticleSys.cpp): FALSE when it is gone; else its emitter's world position and whether it emits
// (FALSE as well while what it is attached to is hidden by the shroud: a looping effect then emits nothing, as the 2003 system would).
Bool RemakeFxSystemState(UnsignedInt systemID, Coord3D *position, Bool *emitting);

struct RemakeFxHooks
{
	enum { REPLACES_PARTICLES = 1, REPLACES_LIGHT = 2, REPLACES_SCORCH = 4, REPLACES_SHAKE = 8 };
	// index of the recipe bound to the FX list of that name, or -1
	Int (*lookup)(const char *fxListName) = nullptr;
	// plays it; returns the kinds of nuggets it replaces (0: nothing was played)
	UnsignedInt (*play)(Int binding, const Coord3D *position, const Matrix3D *transform, Real overrideRadius) = nullptr;
	// a ParticleSystem nugget of that template keeps playing although the binding replaces the list's particles ("keep_systems": the
	// falling casings of a machine gun, which the muzzle recipe does not draw)
	Bool (*keepsSystem)(Int binding, const char *systemTemplateName) = nullptr;
	// Beams (the Particle Cannon): a laser drawable of that object template is drawn by a remake effect instead of its ribbons ...
	Bool (*beamBound)(const char *templateName) = nullptr;
	// ... which is told every client frame where the laser starts and ends and how wide it is (0..1)
	void (*beam)(UnsignedInt drawableID, const char *templateName, const Coord3D *start, const Coord3D *end, Real widthScale) = nullptr;
	// Particle systems (damage smoke and fire on bones, muzzle flashes): index of the binding of that system template, or -1. A bound
	// system emits no particles of its own; the runtime is told its ID and plays the recipe at the system's emitter while it lives.
	Int (*systemLookup)(const char *systemTemplateName) = nullptr;
	void (*systemCreated)(Int binding, UnsignedInt systemID) = nullptr;
	// a scorch mark at that place lies under the scar a running beam effect leaves itself
	Bool (*scorchReplaced)(const Coord3D *position) = nullptr;

	static RemakeFxHooks &instance()
	{
		static RemakeFxHooks hooks;
		return hooks;
	}
};
