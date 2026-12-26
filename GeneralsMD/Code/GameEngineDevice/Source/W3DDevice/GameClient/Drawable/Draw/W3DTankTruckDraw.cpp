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

// FILE: W3DTankTruckDraw.cpp 
// Draw TankTrucks.  Actually, this draws quad cannon which has both treads and wheels.
// Author: Mark Wilczynski, August 2002

#include <stdlib.h>
#include <math.h>
#include <stdio.h>
#include <algorithm>
#include <vector>

#include "Common/Thing.h"
#include "Common/ThingFactory.h"
#include "Common/GameAudio.h"
#include "Common/GlobalData.h"
#include "Common/ThingTemplate.h"
#include "Common/Xfer.h"
#include "GameLogic/Weapon.h"
#include "GameLogic/GameLogic.h"
#include "GameLogic/Module/PhysicsUpdate.h"
#include "GameLogic/Module/BodyModule.h"
#include "GameLogic/ScriptEngine.h"
#include "GameLogic/Module/AIUpdate.h"
#include "GameClient/Drawable.h"
#include "GameClient/ParticleSys.h"
#include "W3DDevice/GameClient/W3DGameClient.h"
#include "W3DDevice/GameClient/Module/W3DTankTruckDraw.h"
#include "WW3D2/matinfo.h"
#include "WW3D2/texture.h"
#include "WW3D2/hlod.h"
#include "WW3D2/mesh.h"
#include "WW3D2/meshmdl.h"

//#define SHOW_TANK_DEBRIS
//-------------------------------------------------------------------------------------------------
W3DTankTruckDrawModuleData::W3DTankTruckDrawModuleData():
	m_treadDebrisNameLeft("TrackDebrisDirtLeft"),
	m_treadDebrisNameRight("TrackDebrisDirtRight"),
	m_treadAnimationRate(0.0f),
	m_treadPivotSpeedFraction(0.6f),
	m_treadDriveSpeedFraction(0.3f)
{
}

//-------------------------------------------------------------------------------------------------
W3DTankTruckDrawModuleData::~W3DTankTruckDrawModuleData()
{
}

//-------------------------------------------------------------------------------------------------
void W3DTankTruckDrawModuleData::buildFieldParse(MultiIniFieldParse& p) 
{
  W3DModelDrawModuleData::buildFieldParse(p);

	static const FieldParse dataFieldParse[] = 
	{
		{ "Dust", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_dustEffectName) },
		{ "DirtSpray", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_dirtEffectName) },
		{ "PowerslideSpray", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_powerslideEffectName) },
		{ "LeftFrontTireBone", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_frontLeftTireBoneName) },
		{ "RightFrontTireBone", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_frontRightTireBoneName) },
		{ "LeftRearTireBone", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_rearLeftTireBoneName) },
		{ "RightRearTireBone", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_rearRightTireBoneName) },
		{ "MidLeftFrontTireBone", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_midFrontLeftTireBoneName) },
		{ "MidRightFrontTireBone", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_midFrontRightTireBoneName) },
		{ "MidLeftRearTireBone", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_midRearLeftTireBoneName) },
		{ "MidRightRearTireBone", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_midRearRightTireBoneName) },
		{ "TireRotationMultiplier", INI::parseReal, NULL, offsetof(W3DTankTruckDrawModuleData, m_rotationSpeedMultiplier) },
		{ "PowerslideRotationAddition", INI::parseReal, NULL, offsetof(W3DTankTruckDrawModuleData, m_powerslideRotationAddition) },
		{ "TreadDebrisLeft", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_treadDebrisNameLeft) },
		{ "TreadDebrisRight", INI::parseAsciiString, NULL, offsetof(W3DTankTruckDrawModuleData, m_treadDebrisNameRight) },
		{ "TreadAnimationRate", INI::parseVelocityReal, NULL, offsetof(W3DTankTruckDrawModuleData, m_treadAnimationRate) },
		{ "TreadPivotSpeedFraction", INI::parseReal, NULL, offsetof(W3DTankTruckDrawModuleData, m_treadPivotSpeedFraction) },
		{ "TreadDriveSpeedFraction", INI::parseReal, NULL, offsetof(W3DTankTruckDrawModuleData, m_treadDriveSpeedFraction) },
		{ 0, 0, 0, 0 }
	};
  p.add(dataFieldParse);
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
W3DTankTruckDraw::W3DTankTruckDraw( Thing *thing, const ModuleData* moduleData ) : W3DModelDraw( thing, moduleData ),
m_dirtEffect(NULL), m_dustEffect(NULL), m_powerslideEffect(NULL), m_effectsInitialized(false),
m_wasAirborne(false), m_isPowersliding(false), m_frontWheelRotation(0), m_rearWheelRotation(0),
m_frontRightTireBone(0), m_frontLeftTireBone(0), m_rearLeftTireBone(0),m_rearRightTireBone(0),
m_prevRenderObj(NULL)
{	 
	//Truck Data
	m_landingSound = *(thing->getTemplate()->getPerUnitSound("TruckLandingSound"));
	m_powerslideSound = *(thing->getTemplate()->getPerUnitSound("TruckPowerslideSound"));

	//Tank data
	m_treadDebrisLeft = NULL;
	m_treadDebrisRight = NULL;

	for (Int i=0; i<MAX_TREADS_PER_TANK; i++)
		m_treads[i].m_robj = NULL;

	m_treadCount=0;

#ifdef SHOW_TANK_DEBRIS
	if (getW3DTankTruckDrawModuleData())
	{
		ParticleSystemTemplate *sysTemplate;

		sysTemplate = TheParticleSystemManager->findTemplate(getW3DTankTruckDrawModuleData()->m_treadDebrisNameLeft);
		if (sysTemplate)
		{
			m_treadDebrisLeft = TheParticleSystemManager->createParticleSystem( sysTemplate );
			m_treadDebrisLeft->attachToDrawable(getDrawable());
DEBUG_CRASH(("test me, may not work (srj)"));
			// important: mark it as do-not-save, since we'll just re-create it when we reload.
			m_treadDebrisLeft->setSaveable(FALSE);
		}

		sysTemplate = TheParticleSystemManager->findTemplate(getW3DTankTruckDrawModuleData()->m_treadDebrisNameRight);
		if (sysTemplate)
		{
			m_treadDebrisRight = TheParticleSystemManager->createParticleSystem( sysTemplate );
			m_treadDebrisRight->attachToDrawable(getDrawable());
DEBUG_CRASH(("test me, may not work (srj)"));
			// important: mark it as do-not-save, since we'll just re-create it when we reload.
			m_treadDebrisRight->setSaveable(FALSE);
		}
	}
#endif
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
W3DTankTruckDraw::~W3DTankTruckDraw()
{
	tossEmitters();

	for (Int i=0; i<MAX_TREADS_PER_TANK; i++)
		if (m_treads[i].m_robj)
			REF_PTR_RELEASE(m_treads[i].m_robj);
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
/**

 * Start creating debris from the tank treads
 */
void W3DTankTruckDraw::startMoveDebris( void )
{
	if (getDrawable()->isDrawableEffectivelyHidden())
		return;
	if (m_treadDebrisLeft)
    m_treadDebrisLeft->start();
	if (m_treadDebrisRight)
    m_treadDebrisRight->start();
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
/**
 * Stop creating debris from the tank treads
 */
void W3DTankTruckDraw::stopMoveDebris( void )
{
  if (m_treadDebrisLeft)
  	m_treadDebrisLeft->stop();
  if (m_treadDebrisRight)
  	m_treadDebrisRight->stop();
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
void W3DTankTruckDraw::tossEmitters()
{
	if (m_dustEffect)
	{
		m_dustEffect->attachToObject(NULL);
		m_dustEffect->destroy();
		m_dustEffect = NULL;
	}
	if (m_dirtEffect)
	{
		m_dirtEffect->attachToObject(NULL);
		m_dirtEffect->destroy();
		m_dirtEffect = NULL;
	}
	if (m_powerslideEffect)
	{
		m_powerslideEffect->attachToObject(NULL);
		m_powerslideEffect->destroy();
		m_powerslideEffect = NULL;
	}
}

//-------------------------------------------------------------------------------------------------
void W3DTankTruckDraw::setFullyObscuredByShroud(Bool fullyObscured)
{
	if (fullyObscured != getFullyObscuredByShroud())
	{
		if (fullyObscured)
			tossEmitters();
		else
			createEmitters();
	}
	W3DModelDraw::setFullyObscuredByShroud(fullyObscured);
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
/**

 * Start creating debris from the tank treads
 */
void W3DTankTruckDraw::createEmitters( void )
{
	if (getDrawable()->isDrawableEffectivelyHidden())
		return;
	if (getW3DTankTruckDrawModuleData())
	{
		const ParticleSystemTemplate *sysTemplate;

		if (!m_dustEffect) {

			sysTemplate = TheParticleSystemManager->findTemplate(getW3DTankTruckDrawModuleData()->m_dustEffectName);
			if (sysTemplate)
			{
				m_dustEffect = TheParticleSystemManager->createParticleSystem( sysTemplate );
				m_dustEffect->attachToObject(getDrawable()->getObject());
				// important: mark it as do-not-save, since we'll just re-create it when we reload.
				m_dustEffect->setSaveable(FALSE);
			}	else {
				if (!getW3DTankTruckDrawModuleData()->m_dustEffectName.isEmpty()) {
					DEBUG_LOG(("*** ERROR - Missing particle system '%s' in thing '%s'\n", 
						getW3DTankTruckDrawModuleData()->m_dustEffectName.str(), getDrawable()->getObject()->getTemplate()->getName().str()));
				}
			}

		}	 
		if (!m_dirtEffect) {
			sysTemplate = TheParticleSystemManager->findTemplate(getW3DTankTruckDrawModuleData()->m_dirtEffectName);
			if (sysTemplate)
			{
				m_dirtEffect = TheParticleSystemManager->createParticleSystem( sysTemplate );
				m_dirtEffect->attachToObject(getDrawable()->getObject());
				// important: mark it as do-not-save, since we'll just re-create it when we reload.
				m_dirtEffect->setSaveable(FALSE);
			}	else {
				if (!getW3DTankTruckDrawModuleData()->m_dirtEffectName.isEmpty()) {
					DEBUG_LOG(("*** ERROR - Missing particle system '%s' in thing '%s'\n", 
						getW3DTankTruckDrawModuleData()->m_dirtEffectName.str(), getDrawable()->getObject()->getTemplate()->getName().str()));
				}
			}
		}
		if (!m_powerslideEffect) {
			sysTemplate = TheParticleSystemManager->findTemplate(getW3DTankTruckDrawModuleData()->m_powerslideEffectName);
			if (sysTemplate)
			{
				m_powerslideEffect = TheParticleSystemManager->createParticleSystem( sysTemplate );
				m_powerslideEffect->attachToObject(getDrawable()->getObject());
				// important: mark it as do-not-save, since we'll just re-create it when we reload.
				m_powerslideEffect->setSaveable(FALSE);
			}	else {
				if (!getW3DTankTruckDrawModuleData()->m_powerslideEffectName.isEmpty()) {
					DEBUG_LOG(("*** ERROR - Missing particle system '%s' in thing '%s'\n", 
						getW3DTankTruckDrawModuleData()->m_powerslideEffectName.str(), getDrawable()->getObject()->getTemplate()->getName().str()));
				}
			}
		}
	}
	
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
/**
 * Stop creating debris from the tank treads
 */
void W3DTankTruckDraw::enableEmitters( Bool enable  )
{
	// don't check... if we are hidden the first time thru, then we'll never create the emitters.
	// eg, if we are loading a game and the unit is in a tunnel, he'll never get emitteres even when he exits.
	//if (!m_effectsInitialized) 
	{
		createEmitters();
		m_effectsInitialized=true;
	}
	if (m_dustEffect)
	{
		if (enable) 
			m_dustEffect->start();
		else
			m_dustEffect->stop();
	}
	if (m_dirtEffect)
	{
		if (enable) 
			m_dirtEffect->start();
		else
			m_dirtEffect->stop();
	}
	if (m_powerslideEffect)
	{
		if (!enable) 
			m_powerslideEffect->stop();
	}
}
//-------------------------------------------------------------------------------------------------
void W3DTankTruckDraw::updateBones( void ) {
	if( getW3DTankTruckDrawModuleData() ) 
	{
		//Front tires
		if( !getW3DTankTruckDrawModuleData()->m_frontLeftTireBoneName.isEmpty() ) 
		{
			m_frontLeftTireBone = getRenderObject()->Get_Bone_Index(getW3DTankTruckDrawModuleData()->m_frontLeftTireBoneName.str());
			DEBUG_ASSERTCRASH(m_frontLeftTireBone, ("Missing front-left tire bone %s in model %s\n", getW3DTankTruckDrawModuleData()->m_frontLeftTireBoneName.str(), getRenderObject()->Get_Name()));
			
			m_frontRightTireBone = getRenderObject()->Get_Bone_Index(getW3DTankTruckDrawModuleData()->m_frontRightTireBoneName.str());
			DEBUG_ASSERTCRASH(m_frontRightTireBone, ("Missing front-right tire bone %s in model %s\n", getW3DTankTruckDrawModuleData()->m_frontRightTireBoneName.str(), getRenderObject()->Get_Name()));
			
			if (!m_frontRightTireBone ) 
			{
				m_frontLeftTireBone = 0;
			}
		}
		//Rear tires
		if( !getW3DTankTruckDrawModuleData()->m_rearLeftTireBoneName.isEmpty() ) 
		{
			m_rearLeftTireBone = getRenderObject()->Get_Bone_Index(getW3DTankTruckDrawModuleData()->m_rearLeftTireBoneName.str());
			DEBUG_ASSERTCRASH(m_rearLeftTireBone, ("Missing rear-left tire bone %s in model %s\n", getW3DTankTruckDrawModuleData()->m_rearLeftTireBoneName.str(), getRenderObject()->Get_Name()));

			m_rearRightTireBone = getRenderObject()->Get_Bone_Index(getW3DTankTruckDrawModuleData()->m_rearRightTireBoneName.str());
			DEBUG_ASSERTCRASH(m_rearRightTireBone, ("Missing rear-left tire bone %s in model %s\n", getW3DTankTruckDrawModuleData()->m_rearRightTireBoneName.str(), getRenderObject()->Get_Name()));

			if (!m_rearRightTireBone) 
			{
				m_rearLeftTireBone = 0;
			}
		}

		//midFront tires
		if( !getW3DTankTruckDrawModuleData()->m_midFrontLeftTireBoneName.isEmpty() ) 
		{
			m_midFrontLeftTireBone = getRenderObject()->Get_Bone_Index(getW3DTankTruckDrawModuleData()->m_midFrontLeftTireBoneName.str());
			DEBUG_ASSERTCRASH(m_midFrontLeftTireBone, ("Missing mid-front-left tire bone %s in model %s\n", getW3DTankTruckDrawModuleData()->m_midFrontLeftTireBoneName.str(), getRenderObject()->Get_Name()));
			
			m_midFrontRightTireBone = getRenderObject()->Get_Bone_Index(getW3DTankTruckDrawModuleData()->m_midFrontRightTireBoneName.str());
			DEBUG_ASSERTCRASH(m_midFrontRightTireBone, ("Missing mid-front-right tire bone %s in model %s\n", getW3DTankTruckDrawModuleData()->m_midFrontRightTireBoneName.str(), getRenderObject()->Get_Name()));
			
			if (!m_midFrontRightTireBone ) 
			{
				m_midFrontLeftTireBone = 0;
			}
		}

		//midRear tires
		if( !getW3DTankTruckDrawModuleData()->m_midRearLeftTireBoneName.isEmpty() ) 
		{
			m_midRearLeftTireBone = getRenderObject()->Get_Bone_Index(getW3DTankTruckDrawModuleData()->m_midRearLeftTireBoneName.str());
			DEBUG_ASSERTCRASH(m_midRearLeftTireBone, ("Missing mid-rear-left tire bone %s in model %s\n", getW3DTankTruckDrawModuleData()->m_midRearLeftTireBoneName.str(), getRenderObject()->Get_Name()));

			m_midRearRightTireBone = getRenderObject()->Get_Bone_Index(getW3DTankTruckDrawModuleData()->m_midRearRightTireBoneName.str());
			DEBUG_ASSERTCRASH(m_midRearRightTireBone, ("Missing mid-rear-right tire bone %s in model %s\n", getW3DTankTruckDrawModuleData()->m_midRearRightTireBoneName.str(), getRenderObject()->Get_Name()));

			if (!m_midRearRightTireBone) 
			{
				m_midRearLeftTireBone = 0;
			}
		}
	}

	m_prevRenderObj = getRenderObject();
}

//-------------------------------------------------------------------------------------------------
void W3DTankTruckDraw::setHidden(Bool h)
{
	W3DModelDraw::setHidden(h);
	if (h)
	{
		enableEmitters(false);
#ifdef SHOW_TANK_DEBRIS
		stopMoveDebris();
#endif
	}
}

/**Update uv coordinates on each tread object to simulate movement*/
void W3DTankTruckDraw::updateTreadPositions(Real uvDelta)
{
	Real offset_u;
	TreadObjectInfo *pTread=m_treads;

	for (Int i=0; i<m_treadCount; i++)
	{
		if (pTread->m_tileLength != 0.0f)
		{
			pTread++;
			continue;
		}
		if (pTread->m_type == TREAD_MIDDLE)	//this tread needs to scroll backwards
			offset_u = pTread->m_materialSettings.customUVOffset.X + uvDelta;
		else
		if (pTread->m_type == TREAD_LEFT)	//this tread needs to scroll forwards
			offset_u = pTread->m_materialSettings.customUVOffset.X + uvDelta;
		else
		if (pTread->m_type == TREAD_RIGHT)	//this tread needs to scroll backwards
			offset_u = pTread->m_materialSettings.customUVOffset.X - uvDelta;
		else
		{
			offset_u = 0.0f;
		}

		// ensure coordinates of offset are in [0, 1] range:
		offset_u = offset_u - WWMath::Floor(offset_u);
		pTread->m_materialSettings.customUVOffset.Set(offset_u,0);
		pTread++;
	}
}

static Bool isRemakeTruckTread(MaterialInfoClass *mat)
{
	for (Int i = 0; i < mat->Texture_Count(); i++)
		if (mat->Peek_Texture(i) && TextureClass::Is_Pbr_Albedo_Name(mat->Peek_Texture(i)->Get_Texture_Name()))
			return TRUE;
	return FALSE;
}

static Bool isRemakeTruckPart(RenderObjClass *part)
{
	MaterialInfoClass *mat = part ? part->Get_Material_Info() : NULL;
	const Bool remake = mat != NULL && isRemakeTruckTread(mat);
	REF_PTR_RELEASE(mat);
	return remake;
}

static void truckPartVertices(RenderObjClass *part, const Matrix3D &toObject, std::vector<Vector3> &out)
{
	out.clear();
	MeshModelClass *mdl = part && part->Class_ID() == RenderObjClass::CLASSID_MESH ? ((MeshClass *)part)->Peek_Model() : NULL;
	if (mdl == NULL || mdl->Get_Vertex_Count() <= 0)
		return;
	Matrix3D m;
	Matrix3D::Multiply(toObject, part->Get_Transform(), &m);
	const Vector3 *v = mdl->Get_Vertex_Array();
	out.resize(mdl->Get_Vertex_Count());
	for (Int i = 0; i < mdl->Get_Vertex_Count(); ++i)
		Matrix3D::Transform_Vector(m, v[i], &out[i]);
}

static Real truckBeltTileLength(RenderObjClass *part, const std::vector<Vector3> &p)
{
	MeshModelClass *mdl = ((MeshClass *)part)->Peek_Model();
	const Vector2 *uv = mdl->Get_UV_Array(0, 0);
	const TriIndex *tri = mdl->Get_Polygon_Array();
	if (uv == NULL || tri == NULL || p.empty())
		return 0.0f;
	Real zlo = 1e30f, zhi = -1e30f;
	for (size_t i = 0; i < p.size(); ++i) { zlo = MIN(zlo, p[i].Z); zhi = MAX(zhi, p[i].Z); }
	std::vector<std::pair<Real, Real> > grads;
	Real total = 0.0f, topX = 0.0f;
	for (Int t = 0; t < (Int)mdl->Get_Polygon_Count(); ++t)
	{
		const Int a = tri[t].I, b = tri[t].J, c = tri[t].K;
		const Vector3 e1 = p[b] - p[a], e2 = p[c] - p[a];
		Vector3 n;
		Vector3::Cross_Product(e1, e2, &n);
		const Real n2 = n.Length2();
		if (n2 < 1e-10f)
			continue;
		const Real du1 = uv[b].X - uv[a].X, du2 = uv[c].X - uv[a].X;
		Vector3 c1, c2;
		Vector3::Cross_Product(e2, n, &c1);
		Vector3::Cross_Product(n, e1, &c2);
		const Vector3 g = (c1 * du1 + c2 * du2) / n2;
		const Real area = sqrtf(n2);
		grads.push_back(std::make_pair(g.Length(), area));
		total += area;
		if ((p[a].Z + p[b].Z + p[c].Z) / 3.0f > (zlo + zhi) * 0.5f)
			topX += g.X * area;
	}
	if (grads.empty() || total <= 0.0f)
		return 0.0f;
	std::sort(grads.begin(), grads.end());
	Real sum = 0.0f, median = grads.back().first;
	for (size_t i = 0; i < grads.size(); ++i)
		if ((sum += grads[i].second) >= total * 0.5f) { median = grads[i].first; break; }
	if (median < 1e-4f)
		return 0.0f;
	return topX < 0.0f ? -1.0f / median : 1.0f / median;
}

/**Grab pointers to the sub-meshes for each tread*/ 
void W3DTankTruckDraw::updateTreadObjects(void)
{
	RenderObjClass *robj=getRenderObject();

	//clear all previous tread pointers
	for (Int i=0; i<m_treadCount; i++)
		REF_PTR_RELEASE(m_treads[i].m_robj);
	m_treadCount = 0;

	//Make sure this object has defined a speed for tread scrolling.
	if (getW3DTankTruckDrawModuleData() && getW3DTankTruckDrawModuleData()->m_treadAnimationRate && robj)
	{
		for (Int i=0; i < robj->Get_Num_Sub_Objects() && m_treadCount < MAX_TREADS_PER_TANK; i++)
		{
			RenderObjClass *subObj=robj->Get_Sub_Object(i);
			const char *meshName;
			//Check if subobject name starts with "TREADS".
			if (subObj && subObj->Class_ID() == RenderObjClass::CLASSID_MESH && subObj->Get_Name()
				&& ( (meshName=strchr(subObj->Get_Name(),'.') ) != NULL && *(meshName++))
				&& _strnicmp(meshName,"TREADS", 6) == 0)
			{
				//check if sub-object has the correct material to do texture scrolling.
				MaterialInfoClass *mat=subObj->Get_Material_Info();
				if (mat)
				{	for (Int j=0; j<mat->Vertex_Material_Count(); j++)
					{
						VertexMaterialClass *vmaterial=mat->Peek_Vertex_Material(j);
						LinearOffsetTextureMapperClass *mapper=(LinearOffsetTextureMapperClass *)vmaterial->Peek_Mapper();
						if (mapper && mapper->Mapper_ID() == TextureMapperClass::MAPPER_ID_LINEAR_OFFSET)
						{	mapper->Set_UV_Offset_Delta(Vector2(0,0));	//disable automatic scrolling
							subObj->Add_Ref();	//increase reference since we're storing the pointer
							m_treads[m_treadCount].m_robj=subObj;
							m_treads[m_treadCount].m_type = TREAD_MIDDLE;	//default type
							subObj->Set_User_Data(&m_treads[m_treadCount].m_materialSettings);	//tell W3D about custom material settings
							m_treads[m_treadCount].m_materialSettings.customUVOffset=Vector2(0,0);
							m_treads[m_treadCount].m_tileLength = 0.0f;
							m_treads[m_treadCount].m_onLeft = FALSE;
							m_treadCount++;
						}
					}
					REF_PTR_RELEASE(mat);
				}
			}
			REF_PTR_RELEASE(subObj);
		}
	}

	updateWheelBones();
	measureTracks();
	m_prevRenderObj = robj;
}

//-------------------------------------------------------------------------------------------------
/** Road wheels, idlers and sprockets of remake half-tracks: bones WHEELL01..08 and WHEELR01..08. */
void W3DTankTruckDraw::updateWheelBones()
{
	m_wheelCount = 0;
	RenderObjClass *robj = getRenderObject();
	static const Bool wheelsOn = !getenv("GENERALS_TANK_WHEELS") || getenv("GENERALS_TANK_WHEELS")[0] != '0';
	if (robj == NULL || !wheelsOn)
		return;
	Matrix3D toObject;
	robj->Get_Transform().Get_Orthogonal_Inverse(toObject);
	Real sumY = 0.0f;
	for (Int side = 0; side < 2; ++side)
	{
		for (Int n = 1; n <= 8 && m_wheelCount < MAX_TANK_WHEELS; ++n)
		{
			char name[16];
			snprintf(name, sizeof(name), "WHEEL%c%02d", side == 0 ? 'L' : 'R', n);
			const Int bone = robj->Get_Bone_Index(name);
			if (bone <= 0)
				continue;
			RenderObjClass *mesh = robj->Get_Num_Sub_Objects_On_Bone(bone) > 0 ? robj->Get_Sub_Object_On_Bone(0, bone) : NULL;
			if (mesh == NULL)
				continue;
			MaterialInfoClass *mat = mesh->Get_Material_Info();
			const Bool remake = mat != NULL && isRemakeTruckTread(mat);
			REF_PTR_RELEASE(mat);
			AABoxClass box;
			mesh->Get_Obj_Space_Bounding_Box(box);
			REF_PTR_RELEASE(mesh);
			if (!remake)
				continue;
			Real radius = MAX(box.Extent.X, box.Extent.Z);
			if (radius < 0.2f || radius > 6.0f)
				radius = 1.4f;
			Vector3 p;
			Matrix3D::Transform_Vector(toObject, robj->Get_Bone_Transform(bone).Get_Translation(), &p);
			m_wheelBone[m_wheelCount] = bone;
			m_wheelRadius[m_wheelCount] = radius;
			m_wheelAngle[m_wheelCount] = 0.0f;
			m_wheelLeft[m_wheelCount] = p.Y > 0.0f;
			sumY += fabs(p.Y);
			++m_wheelCount;
		}
	}
	if (m_wheelCount > 0)
		m_wheelHalfTrack = MAX(sumY / m_wheelCount, 1.0f);
}

void W3DTankTruckDraw::measureTracks()
{
	RenderObjClass *robj = getRenderObject();
	static const Bool on = !getenv("GENERALS_TRACK_TRAVEL") || getenv("GENERALS_TRACK_TRAVEL")[0] != '0';
	static const Bool log = getenv("GENERALS_TRACK_LOG") != NULL && getenv("GENERALS_TRACK_LOG")[0] != '0';
	if (robj == NULL || !on)
		return;
	robj->Get_Bone_Transform(0);
	Matrix3D toObject;
	robj->Get_Transform().Get_Orthogonal_Inverse(toObject);
	std::vector<Vector3> verts, side[2];
	for (Int i = 0; i < m_treadCount; ++i)
	{
		RenderObjClass *part = m_treads[i].m_robj;
		if (!isRemakeTruckPart(part))
			continue;
		truckPartVertices(part, toObject, verts);
		if (verts.empty())
			continue;
		Real y = 0.0f;
		for (size_t k = 0; k < verts.size(); ++k) y += verts[k].Y;
		m_treads[i].m_onLeft = y > 0.0f;
		const Real tile = truckBeltTileLength(part, verts);
		if (fabs(tile) >= 0.2f && fabs(tile) <= 200.0f)
			m_treads[i].m_tileLength = tile;
		std::vector<Vector3> &best = side[m_treads[i].m_onLeft ? 0 : 1];
		if (verts.size() > best.size())
			best = verts;
		if (log)
			printf("[tracks] %s: belt %s, %s side, tile %.3f units\n", robj->Get_Name(), part->Get_Name(), m_treads[i].m_onLeft ? "left" : "right", m_treads[i].m_tileLength);
	}
	if (m_wheelCount == 0 && !side[0].empty() && !side[1].empty())
	{
		Real y0 = 0.0f, y1 = 0.0f;
		for (size_t k = 0; k < side[0].size(); ++k) y0 += side[0][k].Y;
		for (size_t k = 0; k < side[1].size(); ++k) y1 += side[1][k].Y;
		m_wheelHalfTrack = MAX((y0 / side[0].size() - y1 / side[1].size()) * 0.5f, 1.0f);
	}
	for (Int w = 0; w < m_wheelCount; ++w)
	{
		const std::vector<Vector3> &belt = side[m_wheelLeft[w] ? 0 : 1];
		if (belt.empty())
			continue;
		Matrix3D wheelToObject, toWheel;
		Matrix3D::Multiply(toObject, robj->Get_Bone_Transform(m_wheelBone[w]), &wheelToObject);
		wheelToObject.Get_Orthogonal_Inverse(toWheel);
		const Real R = m_wheelRadius[w];
		Real ylo = 1e30f, yhi = -1e30f;
		std::vector<Vector3> around;
		for (size_t k = 0; k < belt.size(); ++k)
		{
			Vector3 l;
			Matrix3D::Transform_Vector(toWheel, belt[k], &l);
			if (fabs(l.Y) < 4.0f && l.X * l.X + l.Z * l.Z < 1.69f * R * R)
			{
				around.push_back(l);
				ylo = MIN(ylo, l.Y); yhi = MAX(yhi, l.Y);
			}
		}
		Real edge = 1e30f;
		const Real yc = (ylo + yhi) * 0.5f, hw = (yhi - ylo) * 0.5f;
		for (size_t k = 0; k < around.size(); ++k)
			if (fabs(around[k].Y - yc) >= 0.75f * hw)
				edge = MIN(edge, sqrtf(around[k].X * around[k].X + around[k].Z * around[k].Z));
		if (edge >= 0.6f * R && edge < 0.98f * R)
			m_wheelRadius[w] = edge;
		if (log)
			printf("[tracks] %s: wheel bone %d, mesh radius %.3f, belt at %.3f, rolls at %.3f\n", robj->Get_Name(), m_wheelBone[w], R,
				edge < 1e29f ? edge : -1.0f, m_wheelRadius[w]);
	}
	if (log)
		fflush(stdout);
}

void W3DTankTruckDraw::trackTravel(Object *obj, PhysicsBehavior *physics)
{
	Coord3D dir;
	obj->getUnitDirectionVector2D(dir);
	const Coord3D *vel = physics->getVelocity();
	const Real along = vel->x * dir.x + vel->y * dir.y;
	const Real turn = atan2(m_lastWheelDirection.x * dir.y - m_lastWheelDirection.y * dir.x, m_lastWheelDirection.x * dir.x + m_lastWheelDirection.y * dir.y);
	m_lastWheelDirection = dir;
	const Real spin = fabs(turn) < 0.5f ? turn * m_wheelHalfTrack : 0.0f;
	m_travelLeft = along - spin;
	m_travelRight = along + spin;
}

void W3DTankTruckDraw::turnWheels()
{
	if (m_wheelCount == 0 || getRenderObject() == NULL)
		return;
	for (Int i = 0; i < m_wheelCount; ++i)
	{
		const Real travel = m_wheelLeft[i] ? m_travelLeft : m_travelRight;
		Real angle = m_wheelAngle[i] + travel / m_wheelRadius[i];
		while (angle > PI) angle -= 2.0f * PI;
		while (angle < -PI) angle += 2.0f * PI;
		m_wheelAngle[i] = angle;
		Matrix3D xf(1);
		xf.Make_Identity();
		xf.Rotate_Y(m_wheelAngle[i]);
		getRenderObject()->Capture_Bone(m_wheelBone[i]);
		getRenderObject()->Control_Bone(m_wheelBone[i], xf);
	}
}

//-------------------------------------------------------------------------------------------------
void W3DTankTruckDraw::onRenderObjRecreated(void)
{
	//DEBUG_LOG(("Old obj %x, newObj %x, new bones %d, old bones %d\n",
	//	m_prevRenderObj, getRenderObject(), getRenderObject()->Get_Num_Bones(), 
	//	m_prevNumBones));
	m_prevRenderObj = NULL;
	m_frontLeftTireBone = 0;
	m_frontRightTireBone = 0;
	m_rearLeftTireBone = 0;
	m_rearRightTireBone = 0;
	m_midFrontLeftTireBone = 0;
	m_midFrontRightTireBone = 0;
	m_midRearLeftTireBone = 0;
	m_midRearRightTireBone = 0;
	updateBones();
	updateTreadObjects();
}

//-------------------------------------------------------------------------------------------------
/** Map behavior states into W3D animations. */
//-------------------------------------------------------------------------------------------------
void W3DTankTruckDraw::doDrawModule(const Matrix3D* transformMtx)
{

	W3DModelDraw::doDrawModule(transformMtx);

	if (!TheGlobalData->m_showClientPhysics)
		return;

 	Bool frozen = TheTacticalView->isTimeFrozen() && !TheTacticalView->isCameraMovementFinished();
 	frozen = frozen || TheScriptEngine->isTimeFrozenDebug() || TheScriptEngine->isTimeFrozenScript();
	if (frozen)
		return;

	const Real ACCEL_THRESHOLD = 0.01f;
	const Real SIZE_CAP = 2.0f;
	// get object from logic
	Object *obj = getDrawable()->getObject();
	if (obj == NULL)
		return;

	if (getRenderObject()==NULL) return;
	if (getRenderObject() != m_prevRenderObj) {
		updateBones();
		updateTreadObjects();
	}
	// get object physics state
	PhysicsBehavior *physics = obj->getPhysics();
	if (physics == NULL)
		return;

	const Coord3D *vel = physics->getVelocity();
	Real speed = physics->getVelocityMagnitude();


	const TWheelInfo *wheelInfo = getDrawable()->getWheelInfo();	// note, can return null!
	if (wheelInfo && (m_frontLeftTireBone || m_rearLeftTireBone)) 
	{
		static Real rotation = 0;
		const Real rotationFactor = getW3DTankTruckDrawModuleData()->m_rotationSpeedMultiplier;
		m_frontWheelRotation += rotationFactor*speed;
		if (m_isPowersliding) 
		{
			m_rearWheelRotation += rotationFactor*(speed+getW3DTankTruckDrawModuleData()->m_powerslideRotationAddition);
		} 
		else 
		{
			m_rearWheelRotation += rotationFactor*speed;
		}
		Matrix3D wheelXfrm(1);
		if (m_frontLeftTireBone) 
		{
			wheelXfrm.Adjust_Z_Translation(wheelInfo->m_frontLeftHeightOffset);		 
			wheelXfrm.Rotate_Z(wheelInfo->m_wheelAngle);
			wheelXfrm.Rotate_Y(m_frontWheelRotation);
			getRenderObject()->Capture_Bone( m_frontLeftTireBone );
			getRenderObject()->Control_Bone( m_frontLeftTireBone, wheelXfrm );

			wheelXfrm.Make_Identity();
			wheelXfrm.Adjust_Z_Translation(wheelInfo->m_frontRightHeightOffset);
			wheelXfrm.Rotate_Z(wheelInfo->m_wheelAngle);
			wheelXfrm.Rotate_Y(m_frontWheelRotation);
			getRenderObject()->Capture_Bone( m_frontRightTireBone );
			getRenderObject()->Control_Bone( m_frontRightTireBone, wheelXfrm );	
		}
		if (m_rearLeftTireBone) 
		{
			wheelXfrm.Make_Identity();
			wheelXfrm.Rotate_Y(m_rearWheelRotation);
			wheelXfrm.Adjust_Z_Translation(wheelInfo->m_rearLeftHeightOffset);
			getRenderObject()->Capture_Bone( m_rearLeftTireBone );
			getRenderObject()->Control_Bone( m_rearLeftTireBone, wheelXfrm );	

			wheelXfrm.Make_Identity();
			wheelXfrm.Rotate_Y(m_rearWheelRotation);
			wheelXfrm.Adjust_Z_Translation(wheelInfo->m_rearRightHeightOffset);
			getRenderObject()->Capture_Bone( m_rearRightTireBone );
			getRenderObject()->Control_Bone( m_rearRightTireBone, wheelXfrm );	
		}
		if (m_midFrontLeftTireBone) 
		{
			wheelXfrm.Adjust_Z_Translation(wheelInfo->m_frontLeftHeightOffset);		 
			wheelXfrm.Rotate_Z(wheelInfo->m_wheelAngle);
			wheelXfrm.Rotate_Y(m_midFrontWheelRotation);
			getRenderObject()->Capture_Bone( m_midFrontLeftTireBone );
			getRenderObject()->Control_Bone( m_midFrontLeftTireBone, wheelXfrm );

			wheelXfrm.Make_Identity();
			wheelXfrm.Adjust_Z_Translation(wheelInfo->m_frontRightHeightOffset);
			wheelXfrm.Rotate_Z(wheelInfo->m_wheelAngle);
			wheelXfrm.Rotate_Y(m_midFrontWheelRotation);
			getRenderObject()->Capture_Bone( m_midFrontRightTireBone );
			getRenderObject()->Control_Bone( m_midFrontRightTireBone, wheelXfrm );	
		}
		if (m_midRearLeftTireBone) 
		{
			wheelXfrm.Make_Identity();
			wheelXfrm.Rotate_Y(m_midRearWheelRotation);
			wheelXfrm.Adjust_Z_Translation(wheelInfo->m_rearLeftHeightOffset);
			getRenderObject()->Capture_Bone( m_midRearLeftTireBone );
			getRenderObject()->Control_Bone( m_midRearLeftTireBone, wheelXfrm );	

			wheelXfrm.Make_Identity();
			wheelXfrm.Rotate_Y(m_midRearWheelRotation);
			wheelXfrm.Adjust_Z_Translation(wheelInfo->m_rearRightHeightOffset);
			getRenderObject()->Capture_Bone( m_midRearRightTireBone );
			getRenderObject()->Control_Bone( m_midRearRightTireBone, wheelXfrm );	
		}
	}

	Bool wasPowersliding = m_isPowersliding;
	m_isPowersliding = false;
	if (physics->isMotive() && !obj->isSignificantlyAboveTerrain()) {
		enableEmitters(true);
		Coord3D accel = *physics->getAcceleration();
		accel.z = 0; // ignore gravitational force.
		Bool accelerating = accel.length()>ACCEL_THRESHOLD;
		//DEBUG_LOG(("Accel %f, speed %f\n", accel.length(), speed));
		if (accelerating)	{
			Real dot = accel.x*vel->x + accel.y*vel->y;
			if (dot<0) {
				accelerating = false;  // decelerating, actually.
			}
		}
		if (m_dustEffect) {
			// Need more dust the faster we go.
			if (speed>SIZE_CAP) {
				speed = SIZE_CAP;
			}
			m_dustEffect->setSizeMultiplier(speed);	 
		}
		if (m_dirtEffect) {
			if (wheelInfo && wheelInfo->m_framesAirborne>3) {
				// See W3DTruckDraw: the landing puff is the dust system's, and this branch reached
				// it while guarded on the dirt system - a null dereference for anything with a
				// DirtSpray and no Dust.
				if (m_dustEffect) {
					Real factor = 1 + wheelInfo->m_framesAirborne/16;
					if (factor>2.0) factor = 2.0;
					m_dustEffect->setSizeMultiplier(factor*SIZE_CAP);
					m_dustEffect->trigger();
				}
				m_landingSound.setPosition(obj->getPosition());
				TheAudio->addAudioEvent(&m_landingSound);
			}
		}
		if (m_powerslideEffect) {
			if (physics->getTurning() == TURN_NONE) {
				m_powerslideEffect->stop();
			}	else {
				m_isPowersliding = true;
				m_powerslideEffect->start();
			}
		}
		// once, not twice: the else of the airborne branch above said exactly this
		if (m_dirtEffect && (!accelerating || speed>2.0f)) {
			m_dirtEffect->stop();
		}
	}
	else
		enableEmitters(false);

	m_wasAirborne = obj->isSignificantlyAboveTerrain();

	if(!wasPowersliding && m_isPowersliding) {
		// start sound
		m_powerslideSound.setObjectID(obj->getID());
		m_powerslideSound.setPlayingHandle(TheAudio->addAudioEvent(&m_powerslideSound));
	}	else if (wasPowersliding && !m_isPowersliding) {
		TheAudio->removeAudioEvent(m_powerslideSound.getPlayingHandle());
	}

	//Tank update
#ifdef SHOW_TANK_DEBRIS
	const Real DEBRIS_THRESHOLD = 0.00001f;

		// if tank is moving, kick up dust and debris
	Real velMag = vel->x*vel->x + vel->y*vel->y;		// only care about moving on the ground

	if (velMag > DEBRIS_THRESHOLD && !getDrawable()->isDrawableEffectivelyHidden() && !getFullyObscuredByShroud())
		startMoveDebris();
	else
		stopMoveDebris();

	// kick debris higher the faster we move
	Coord3D velMult;
	velMag = (Real)sqrt( velMag );

	velMult.x = 0.5f * velMag + 0.1f;
	if (velMult.x > 1.0f)
		velMult.x = 1.0f;

	velMult.y = velMult.x;

	velMult.z = velMag + 0.1f;
	if (velMult.z > 1.0f)
		velMult.z = 1.0f;

	m_treadDebrisLeft->setVelocityMultiplier( &velMult );
	m_treadDebrisRight->setVelocityMultiplier( &velMult );

	m_treadDebrisLeft->setBurstCountMultiplier( velMult.z );
	m_treadDebrisRight->setBurstCountMultiplier( velMult.z );
#endif
	trackTravel(obj, physics);
	turnWheels();

	// Remake belts with a measured tile: scrolled by the distance their track ran (as the wheels turn)
	for (Int i = 0; i < m_treadCount; ++i)
		if (m_treads[i].m_tileLength != 0.0f)
		{
			const Real travel = m_treads[i].m_onLeft ? m_travelLeft : m_travelRight;
			Real offset_u = m_treads[i].m_materialSettings.customUVOffset.X - travel / m_treads[i].m_tileLength;
			offset_u = offset_u - WWMath::Floor(offset_u);
			m_treads[i].m_materialSettings.customUVOffset.Set(offset_u, 0);
		}

	//Update movement of treads
	if (m_treadCount)
	{
		Real offset_u;
		Real treadScrollSpeed=getW3DTankTruckDrawModuleData()->m_treadAnimationRate;
		TreadObjectInfo *pTread=m_treads;
		Real maxSpeed=obj->getAIUpdateInterface()->getCurLocomotorSpeed();
/* Commented out because these vehicles are presumed not to turn via treads.
		PhysicsTurningType turn=physics->getTurning();
		//For optimization sake, we only do complex tread scrolling when tank
		//is mostly stationary and turning
		if ((turn=physics->getTurning()) != TURN_NONE && physics->getSpeed()/maxSpeed < getW3DTankTruckDrawModuleData()->m_treadPivotSpeedFraction)
		{
			if (turn == TURN_NEGATIVE)	//turning right
				updateTreadPositions(-treadScrollSpeed);
			else	//turning left
				updateTreadPositions(treadScrollSpeed);
		}
		else*/
		if (physics->isMotive() && maxSpeed > 0.0f && physics->getVelocityMagnitude()/maxSpeed >= getW3DTankTruckDrawModuleData()->m_treadDriveSpeedFraction)
		{	//do simple scrolling based only on speed when tank is moving straight at high speed.
			//we stop scrolling when tank slows down to reduce the appearance of sliding
			//tread scrolling speed was not directly tied into tank velocity because it looked odd
			//under certain situations when tank moved sideways.
			for (Int i=0; i<m_treadCount; i++)
			{
				if (pTread->m_tileLength != 0.0f)
				{
					pTread++;
					continue;
				}
				offset_u = pTread->m_materialSettings.customUVOffset.X - treadScrollSpeed;
				// ensure coordinates of offset are in [0, 1] range:
				offset_u = offset_u - WWMath::Floor(offset_u);
				pTread->m_materialSettings.customUVOffset.Set(offset_u,0);
				pTread++;
			}
		}
	}
}

// ------------------------------------------------------------------------------------------------
/** CRC */
// ------------------------------------------------------------------------------------------------
void W3DTankTruckDraw::crc( Xfer *xfer )
{

	// extend base class
	W3DModelDraw::crc( xfer );

}  // end crc

// ------------------------------------------------------------------------------------------------
/** Xfer method
	* Version Info:
	* 1: Initial version */
// ------------------------------------------------------------------------------------------------
void W3DTankTruckDraw::xfer( Xfer *xfer )
{

	// version
	XferVersion currentVersion = 1;
	XferVersion version = currentVersion;
	xfer->xferVersion( &version, currentVersion );

	// extend base class
	W3DModelDraw::xfer( xfer );

	// John A and Mark W say there is no data to save here

}  // end xfer

// ------------------------------------------------------------------------------------------------
/** Load post process */
// ------------------------------------------------------------------------------------------------
void W3DTankTruckDraw::loadPostProcess( void )
{

	// extend base class
	W3DModelDraw::loadPostProcess();

	// toss any existing ones (no need to re-create; we'll do that on demand)
	tossEmitters();

}  // end loadPostProcess
