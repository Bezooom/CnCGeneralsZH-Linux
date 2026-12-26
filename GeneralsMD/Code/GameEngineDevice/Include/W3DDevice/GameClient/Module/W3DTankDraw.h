/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

////////////////////////////////////////////////////////////////////////////////
//																																						//
//  (c) 2001-2003 Electronic Arts Inc.																				//
//																																						//
////////////////////////////////////////////////////////////////////////////////

// FIEL: W3DTankDraw.h ////////////////////////////////////////////////////////////////////////////
// Draw a tank
// Author: Michael S. Booth, October 2001
///////////////////////////////////////////////////////////////////////////////////////////////////

#pragma once

#ifndef _W3D_TANK_DRAW_H_
#define _W3D_TANK_DRAW_H_

// INCLUDES ///////////////////////////////////////////////////////////////////////////////////////
#include "Common/DrawModule.h"
#include "GameClient/ParticleSys.h"
#include "W3DDevice/GameClient/Module/W3DModelDraw.h"
#if defined(_WIN32)
#include "WW3D2/HAnim.h"
#else
#include "WW3D2/hanim.h"
#endif
#if defined(_WIN32)
#include "WW3D2/RendObj.h"
#else
#include "WW3D2/rendobj.h"
#endif
#if defined(_WIN32)
#include "WW3D2/Part_Emt.h"
#else
#include "WW3D2/part_emt.h"
#endif

class PhysicsBehavior;
class Object;

//-------------------------------------------------------------------------------------------------
class W3DTankDrawModuleData : public W3DModelDrawModuleData
{
public:
	AsciiString m_treadDebrisNameLeft;
	AsciiString m_treadDebrisNameRight;

	Real m_treadAnimationRate;	///<amount of tread texture to scroll per sec.  1.0 == full width.
	Real m_treadPivotSpeedFraction;	///<fraction of locomotor speed below which we allow pivoting.
	Real m_treadDriveSpeedFraction;	///<fraction of locomotor speed below which treads stop animating.

	W3DTankDrawModuleData();
	~W3DTankDrawModuleData();
	static void buildFieldParse(MultiIniFieldParse& p);
};

//-------------------------------------------------------------------------------------------------
class W3DTankDraw : public W3DModelDraw
{

	MEMORY_POOL_GLUE_WITH_USERLOOKUP_CREATE( W3DTankDraw, "W3DTankDraw" )
	MAKE_STANDARD_MODULE_MACRO_WITH_MODULE_DATA( W3DTankDraw, W3DTankDrawModuleData )
		
public:

	W3DTankDraw( Thing *thing, const ModuleData* moduleData );
	// virtual destructor prototype provided by memory pool declaration

	virtual void setHidden(Bool h);
	virtual void doDrawModule(const Matrix3D* transformMtx);
	virtual void setFullyObscuredByShroud(Bool fullyObscured);

protected:
	virtual void onRenderObjRecreated(void);

protected:

	/// debris emitters for when tank is moving
	ParticleSystem* m_treadDebrisLeft;
	ParticleSystem* m_treadDebrisRight;

	RenderObjClass *m_prevRenderObj;

	enum TreadType { TREAD_LEFT, TREAD_RIGHT, TREAD_MIDDLE };	//types of treads for different vehicles
	enum {MAX_TREADS_PER_TANK=16};	// remake belts: up to four belts at three levels of detail (the Overlord)

	struct TreadObjectInfo
	{
		RenderObjClass	*m_robj;	///<sub-object for tread
		TreadType	m_type;			///<kind of tread
		RenderObjClass::Material_Override m_materialSettings;	///<used to set current uv scroll amount.
		Real m_tileLength;		///< remake belt: length along the belt of one U unit of its texture (0: scrolled the 2003 way)
		Bool m_onLeft;			///< remake belt: on the +Y side of the model
	};

	TreadObjectInfo m_treads[MAX_TREADS_PER_TANK];
	Int m_treadCount;
	Coord3D m_lastDirection;		///< orientation of tank last time it was drawn.
	Coord3D m_lastStepDirection = { 1.0f, 0.0f, 0.0f };		///< the same for tracks of modelled links (remake assets)

	// Road wheels, idlers and sprockets of remake tanks (nodes WHEELL01..08 / WHEELR01..08, pivot on the axle, axle along local Y): they
	// turn with the travel of their track (docs/REMAKE_ASSETS.md, "Tracks").
	enum { MAX_TANK_WHEELS = 16 };
	Int m_wheelBone[MAX_TANK_WHEELS];
	Real m_wheelRadius[MAX_TANK_WHEELS];
	Real m_wheelAngle[MAX_TANK_WHEELS];
	Bool m_wheelLeft[MAX_TANK_WHEELS];		///< on the +Y side of the model (the left of a vehicle looking along +X)
	Int m_wheelCount = 0;
	Real m_wheelHalfTrack = 7.0f;		///< half the distance between the two tracks (from the wheels' positions)
	Coord3D m_lastWheelDirection = { 1.0f, 0.0f, 0.0f };
	Real m_travelLeft = 0.0f, m_travelRight = 0.0f;		///< travel of the left / right track in the last logic frame (world units, + forward)
	Real m_linkPitch = 0.0f;		///< tracks of modelled links: length of one link (0: stepped the fixed way)
	Bool m_stepSlot0Left = TRUE;		///< tracks of modelled links: the HLOD's step slot 0 (parts not named TREADSR*) is the +Y track
	void updateWheelBones();
	void measureTracks();
	void trackTravel(Object *obj, PhysicsBehavior *physics);
	void turnWheels();

	void createEmitters( void );					///< Create particle effects.
	void tossEmitters( void );					///< Create particle effects.

	void startMoveDebris( void );												///< start creating debris from the tank treads
	void stopMoveDebris( void );												///< stop creating debris from the tank treads
	void updateTreadObjects(void);												///< update pointers to sub-objects like treads.
	void updateTreadPositions(Real uvDelta);									///< update uv coordinates on each tread
};

#endif // _W3D_TANK_DRAW_H_

