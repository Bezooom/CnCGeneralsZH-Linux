/*
**	Remake effects: the runtime that plays effect recipes of a mod pack in place of FX lists. See docs/REMAKE_EFFECTS.md and
**	W3DRemakeFx.cpp.
*/

#pragma once

#include "Lib/BaseType.h"

class CameraClass;
class RenderObjClass;

namespace W3DRemakeFx
{
	/// Once per rendered scene, before anything is drawn: advances the running effects and hands their lights, flash and exposure to the renderer.
	void beginScene();
	/// After the opaque scene: the decals of the effects.
	void drawDecals(const CameraClass &camera);
	/// After the scene's own particles: everything see-through of the effects, sorted back to front.
	void drawEffects(const CameraClass &camera);
	/// Before the scene's own particles: submits everything see-through of the effects; the renderer sorts it together with the particles.
	void submitEffects(const CameraClass &camera);
	/// After the scene's own particles: draws what submitEffects left (the effects nearer than every particle, and the event lights).
	void finishEffects();
	/// Plays a recipe by name at a world position (benchmark, tests). False: no such recipe in the loaded packs.
	Bool play(const char *recipeName, const Coord3D &position, Real scale);
	/// True when a pack with effect recipes is loaded and the effects are not switched off (GENERALS_VFX=0).
	Bool isActive();
	/// A remade structure's render object (GLA holes, ruins): its flat, upward facing, alpha blended cards near the ground are drawn as
	/// decals laid on the terrain instead (the card meshes are hidden while the decals are drawn). Holds a reference until the object
	/// leaves the scene. GENERALS_GROUND_CARDS=0: the cards stay as they are.
	void adoptGroundCards(RenderObjClass *robj);
	/// A particle system bound to a recipe ("particle_system" bindings) plays it at another size: the smoke of a wreck. Call right
	/// after creating the system; nothing happens for systems that are not bound.
	void setSystemScale(UnsignedInt systemID, Real scale);
}
