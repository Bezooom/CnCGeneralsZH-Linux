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

// FILE: W3DTankDraw.cpp //////////////////////////////////////////////////////////////////////////
// Draw turreted tanks
// Michael S. Booth, October 2001
///////////////////////////////////////////////////////////////////////////////////////////////////

// INCLUDES ///////////////////////////////////////////////////////////////////////////////////////
#include <stdlib.h>
#include <math.h>
#include <stdio.h>
#include <algorithm>
#include <vector>
#include "Common/Thing.h"
#include "Common/ThingFactory.h"
#include "Common/GameAudio.h"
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
#include "W3DDevice/GameClient/Module/W3DTankDraw.h"
#include "WW3D2/matinfo.h"
#include "WW3D2/texture.h"
#include "WW3D2/hlod.h"
#include "WW3D2/mesh.h"
#include "WW3D2/meshmdl.h"

#ifdef _INTERNAL
// for occasional debugging...
//#pragma optimize("", off)
//#pragma MESSAGE("************************************** WARNING, optimization disabled for debugging purposes")
#endif

class Matrix3D;

//-------------------------------------------------------------------------------------------------
W3DTankDrawModuleData::W3DTankDrawModuleData() :
	m_treadDebrisNameLeft("TrackDebrisDirtLeft"),
	m_treadDebrisNameRight("TrackDebrisDirtRight"),
	m_treadAnimationRate(0.0f),
	m_treadPivotSpeedFraction(0.6f),
	m_treadDriveSpeedFraction(0.3f)
{
}

//-------------------------------------------------------------------------------------------------
W3DTankDrawModuleData::~W3DTankDrawModuleData()
{
}

//-------------------------------------------------------------------------------------------------
void W3DTankDrawModuleData::buildFieldParse(MultiIniFieldParse& p) 
{
  W3DModelDrawModuleData::buildFieldParse(p);

	static const FieldParse dataFieldParse[] = 
	{
		{ "TreadDebrisLeft", INI::parseAsciiString, NULL, offsetof(W3DTankDrawModuleData, m_treadDebrisNameLeft) },
		{ "TreadDebrisRight", INI::parseAsciiString, NULL, offsetof(W3DTankDrawModuleData, m_treadDebrisNameRight) },
		{ "TreadAnimationRate", INI::parseVelocityReal, NULL, offsetof(W3DTankDrawModuleData, m_treadAnimationRate) },
		{ "TreadPivotSpeedFraction", INI::parseReal, NULL, offsetof(W3DTankDrawModuleData, m_treadPivotSpeedFraction) },
		{ "TreadDriveSpeedFraction", INI::parseReal, NULL, offsetof(W3DTankDrawModuleData, m_treadDriveSpeedFraction) },
		{ 0, 0, 0, 0 }
	};
  p.add(dataFieldParse);
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
W3DTankDraw::W3DTankDraw( Thing *thing, const ModuleData* moduleData )
: W3DModelDraw( thing, moduleData ),m_prevRenderObj(NULL), m_treadDebrisLeft(NULL), m_treadDebrisRight(NULL)
{
	m_treadDebrisLeft = NULL;
	m_treadDebrisRight = NULL;

	for (Int i=0; i<MAX_TREADS_PER_TANK; i++)
		m_treads[i].m_robj = NULL;

	m_treadCount=0;
	//Assume all things face along x axis when created.
	m_lastDirection.x=1.0f;
	m_lastDirection.y=0.0f;
	m_lastDirection.z=0.0f;

	createEmitters();
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
void W3DTankDraw::tossEmitters( void )
{
	if (m_treadDebrisLeft)
	{
		m_treadDebrisLeft->attachToObject(NULL);
		m_treadDebrisLeft->destroy();
		m_treadDebrisLeft = NULL;
	}
	if (m_treadDebrisRight)
	{
		m_treadDebrisRight->attachToObject(NULL);
		m_treadDebrisRight->destroy();
		m_treadDebrisRight = NULL;
	}
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
void W3DTankDraw::createEmitters( void )
{
	if (!m_treadDebrisLeft)
	{
		const ParticleSystemTemplate *sysTemplate;
		sysTemplate = TheParticleSystemManager->findTemplate(getW3DTankDrawModuleData()->m_treadDebrisNameLeft);
		if (sysTemplate)
		{
			m_treadDebrisLeft = TheParticleSystemManager->createParticleSystem( sysTemplate );
			m_treadDebrisLeft->attachToDrawable(getDrawable());
			// important: mark it as do-not-save, since we'll just re-create it when we reload.
			m_treadDebrisLeft->setSaveable(FALSE);
			// they come into being stopped.
	  	m_treadDebrisLeft->stop();
		}
	}
	if (!m_treadDebrisRight)
	{
		const ParticleSystemTemplate *sysTemplate;
		sysTemplate = TheParticleSystemManager->findTemplate(getW3DTankDrawModuleData()->m_treadDebrisNameRight);
		if (sysTemplate)
		{
			m_treadDebrisRight = TheParticleSystemManager->createParticleSystem( sysTemplate );
			m_treadDebrisRight->attachToDrawable(getDrawable());
			// important: mark it as do-not-save, since we'll just re-create it when we reload.
			m_treadDebrisRight->setSaveable(FALSE);
			// they come into being stopped.
	  	m_treadDebrisRight->stop();
		}
	}
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
W3DTankDraw::~W3DTankDraw()
{
	for (Int i=0; i<MAX_TREADS_PER_TANK; i++)
		if (m_treads[i].m_robj)
			REF_PTR_RELEASE(m_treads[i].m_robj);
}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
/**

 * Start creating debris from the tank treads
 */
void W3DTankDraw::startMoveDebris( void )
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
void W3DTankDraw::stopMoveDebris( void )
{
  if (m_treadDebrisLeft)
  	m_treadDebrisLeft->stop();
  if (m_treadDebrisRight)
  	m_treadDebrisRight->stop();
}

//-------------------------------------------------------------------------------------------------
void W3DTankDraw::setHidden(Bool h)
{
	W3DModelDraw::setHidden(h);
	if (h)
	{
		stopMoveDebris();
	}
}

//-------------------------------------------------------------------------------------------------
void W3DTankDraw::setFullyObscuredByShroud(Bool fullyObscured)
{
	if (fullyObscured != getFullyObscuredByShroud())
	{
		if (fullyObscured)
			stopMoveDebris();
	}
	W3DModelDraw::setFullyObscuredByShroud(fullyObscured);
}

/**Update uv coordinates on each tread object to simulate movement*/
void W3DTankDraw::updateTreadPositions(Real uvDelta)
{
	Real offset_u;
	TreadObjectInfo *pTread=m_treads;

	for (Int i=0; i<m_treadCount; i++)
	{
		if (pTread->m_tileLength != 0.0f)	// a remake belt: scrolled by its track's travel (doDrawModule)
		{
			pTread++;
			continue;
		}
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

// A tread mesh of a remake model (its material binds a "<set>_alb" texture)
static Bool isRemakeTread(MaterialInfoClass *mat)
{
	for (Int i = 0; i < mat->Texture_Count(); i++)
		if (mat->Peek_Texture(i) && TextureClass::Is_Pbr_Albedo_Name(mat->Peek_Texture(i)->Get_Texture_Name()))
			return TRUE;
	return FALSE;
}

// U scrolled per logic frame. Remake belts whose object has no TreadAnimationRate in its INI get a sixteenth of the texture.
static Real treadScrollRate(const W3DTankDrawModuleData *data)
{
	if (data->m_treadAnimationRate != 0.0f)
		return data->m_treadAnimationRate;
	static const Real rate = getenv("GENERALS_TREAD_RATE") ? (Real)atof(getenv("GENERALS_TREAD_RATE")) : 1.0f / 16.0f;
	return rate;
}

/**Grab pointers to the sub-meshes for each tread*/
void W3DTankDraw::updateTreadObjects()
{
	RenderObjClass *robj=getRenderObject();

	//clear all previous tread pointers
	for (Int i=0; i<m_treadCount; i++)
		REF_PTR_RELEASE(m_treads[i].m_robj);
	m_treadCount = 0;

	//Make sure this object has defined a speed for tread scrolling. Remake belts scroll without one: treadScrollRate() gives them a default.
	if (getW3DTankDrawModuleData() && robj)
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
				if (mat && getW3DTankDrawModuleData()->m_treadAnimationRate == 0.0f && !isRemakeTread(mat))
					REF_PTR_RELEASE(mat);		// a 2003 tread without a rate in the INI stays still, as it always did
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
							m_treads[m_treadCount].m_tileLength = 0.0f;		// measureTracks() sets it for remake belts
							m_treads[m_treadCount].m_onLeft = FALSE;
							switch (meshName[6])	//check next character after 'TREADS'
							{
								case 'L':
								case 'l':	m_treads[m_treadCount].m_type = TREAD_LEFT;
										break;
								case 'R':
								case 'r':	m_treads[m_treadCount].m_type = TREAD_RIGHT;
										break;
							}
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
// Remake tracks are measured from their meshes: object space vertices of a part, the length along a belt
// of one U unit of its texture, and the pitch of a track of modelled links.
static Bool isRemakePart(RenderObjClass *part)
{
	MaterialInfoClass *mat = part ? part->Get_Material_Info() : NULL;
	const Bool remake = mat != NULL && isRemakeTread(mat);
	REF_PTR_RELEASE(mat);
	return remake;
}

static void partVertices(RenderObjClass *part, const Matrix3D &toObject, std::vector<Vector3> &out)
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

// Length along the belt of one U unit (the area weighted median of 1 / |grad U| over its triangles), negative when U runs backwards along
// the top run (the engine scrolls forward travel as decreasing U). 0 if the mesh has no usable UVs.
static Real beltTileLength(RenderObjClass *part, const std::vector<Vector3> &p)
{
	MeshModelClass *mdl = ((MeshClass *)part)->Peek_Model();
	const Vector2 *uv = mdl->Get_UV_Array(0, 0);
	const TriIndex *tri = mdl->Get_Polygon_Array();
	if (uv == NULL || tri == NULL || p.empty())
		return 0.0f;
	Real zlo = 1e30f, zhi = -1e30f;
	for (size_t i = 0; i < p.size(); ++i) { zlo = MIN(zlo, p[i].Z); zhi = MAX(zhi, p[i].Z); }
	std::vector<std::pair<Real, Real> > grads;		// |grad U|, area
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
		const Vector3 g = (c1 * du1 + c2 * du2) / n2;		// g . e1 = du1, g . e2 = du2, in the triangle's plane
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

//-------------------------------------------------------------------------------------------------
/** Measures the remake tracks of the model: the tile length of each scrolling belt, the pitch of tracks of modelled links, and the radius
    at which each wheel meets its belt (a sprocket's teeth reach through the belt, so its mesh is larger than where the belt runs). */
void W3DTankDraw::measureTracks()
{
	m_linkPitch = 0.0f;
	m_stepSlot0Left = TRUE;
	RenderObjClass *robj = getRenderObject();
	static const Bool on = !getenv("GENERALS_TRACK_TRAVEL") || getenv("GENERALS_TRACK_TRAVEL")[0] != '0';
	static const Bool log = getenv("GENERALS_TRACK_LOG") != NULL && getenv("GENERALS_TRACK_LOG")[0] != '0';
	if (robj == NULL || !on)
		return;
	robj->Get_Bone_Transform(0);		// brings the parts' transforms up to date
	Matrix3D toObject;
	robj->Get_Transform().Get_Orthogonal_Inverse(toObject);
	std::vector<Vector3> verts, side[2];		// the largest track mesh on each side (0 = +Y)

	// scrolling belts
	for (Int i = 0; i < m_treadCount; ++i)
	{
		RenderObjClass *part = m_treads[i].m_robj;
		if (!isRemakePart(part))
			continue;
		partVertices(part, toObject, verts);
		if (verts.empty())
			continue;
		Real y = 0.0f;
		for (size_t k = 0; k < verts.size(); ++k) y += verts[k].Y;
		m_treads[i].m_onLeft = y > 0.0f;
		const Real tile = beltTileLength(part, verts);
		if (fabs(tile) >= 0.2f && fabs(tile) <= 200.0f)
			m_treads[i].m_tileLength = tile;
		std::vector<Vector3> &best = side[m_treads[i].m_onLeft ? 0 : 1];
		if (verts.size() > best.size())
			best = verts;
		if (log)
			printf("[tracks] %s: belt %s, %s side, tile %.3f units\n", robj->Get_Name(), part->Get_Name(), m_treads[i].m_onLeft ? "left" : "right", m_treads[i].m_tileLength);
	}

	// a tank without remake wheels (the Overlord) turns its belts on the spot about half the distance between them
	if (m_wheelCount == 0 && !side[0].empty() && !side[1].empty())
	{
		Real y0 = 0.0f, y1 = 0.0f;
		for (size_t k = 0; k < side[0].size(); ++k) y0 += side[0][k].Y;
		for (size_t k = 0; k < side[1].size(); ++k) y1 += side[1][k].Y;
		m_wheelHalfTrack = MAX((y0 / side[0].size() - y1 / side[1].size()) * 0.5f, 1.0f);
	}

	// tracks of modelled links: NAME, NAME@1 .. NAME@3, each piece moved a quarter link further
	HLodClass *hlod = robj->Class_ID() == RenderObjClass::CLASSID_HLOD ? static_cast<HLodClass *>(robj) : NULL;
	if (hlod != NULL && hlod->Get_Mesh_Step_Count() > 1)
	{
		std::vector<Real> d;
		for (Int i = 0; i < robj->Get_Num_Sub_Objects(); ++i)
		{
			RenderObjClass *base = robj->Get_Sub_Object(i);
			const char *dot = base && base->Get_Name() ? strchr(base->Get_Name(), '.') : NULL;
			if (dot && _strnicmp(dot + 1, "TREADS", 6) == 0 && strchr(dot, '@') == NULL && isRemakePart(base))
			{
				partVertices(base, toObject, verts);
				Real y = 0.0f;
				for (size_t k = 0; k < verts.size(); ++k) y += verts[k].Y;
				std::vector<Vector3> &best = side[y > 0.0f ? 0 : 1];
				if (verts.size() > best.size())
					best = verts;
				if (toupper((unsigned char)dot[7]) == 'R' && !verts.empty())
					m_stepSlot0Left = y <= 0.0f;		// the TREADSR* parts are slot 1
				char next[64];
				snprintf(next, sizeof(next), "%s@1", base->Get_Name());
				for (Int j = 0; j < robj->Get_Num_Sub_Objects(); ++j)
				{
					RenderObjClass *step = robj->Get_Sub_Object(j);
					if (step && step->Get_Name() && _stricmp(step->Get_Name(), next) == 0)
					{
						std::vector<Vector3> v1;
						partVertices(step, toObject, v1);
						if (v1.size() == verts.size())
							for (size_t k = 0; k < verts.size(); ++k)
								d.push_back((v1[k] - verts[k]).Length());
					}
					REF_PTR_RELEASE(step);
				}
			}
			REF_PTR_RELEASE(base);
		}
		if (!d.empty())
		{
			std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
			const Real pitch = d[d.size() / 2] * hlod->Get_Mesh_Step_Count();
			if (pitch >= 0.2f && pitch <= 20.0f)
				m_linkPitch = pitch;
		}
		if (log)
			printf("[tracks] %s: modelled links, pitch %.3f units, %d steps, slot 0 = %s track\n", robj->Get_Name(), m_linkPitch,
				hlod->Get_Mesh_Step_Count(), m_stepSlot0Left ? "left" : "right");
	}

	// where each wheel meets its belt: the least distance from the axle of the belt's edges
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

//-------------------------------------------------------------------------------------------------
/** Road wheels, idlers and sprockets of remake tanks: bones WHEELL01..08 and WHEELR01..08 with their pivot on the axle and the axle along
    local Y. Their rolling radius is half the height of the mesh on the bone; which track they run in, from where the bone is. */
void W3DTankDraw::updateWheelBones()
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
			const Bool remake = mat != NULL && isRemakeTread(mat);		// the 2003 art has no such wheels: never touch its bones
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

//-------------------------------------------------------------------------------------------------
/** The travel of each track since the last logic frame: forward and back with the tank's speed, against each other while it turns on the
    spot (the tracks then run at the turn rate times half the distance between them). */
void W3DTankDraw::trackTravel(Object *obj, PhysicsBehavior *physics)
{
	Coord3D dir;
	obj->getUnitDirectionVector2D(dir);
	const Coord3D *vel = physics->getVelocity();
	const Real along = vel->x * dir.x + vel->y * dir.y;		// world units per logic frame, + forward
	// turn since the last frame (radians, + = to the left)
	const Real turn = atan2(m_lastWheelDirection.x * dir.y - m_lastWheelDirection.y * dir.x, m_lastWheelDirection.x * dir.x + m_lastWheelDirection.y * dir.y);
	m_lastWheelDirection = dir;
	const Real spin = fabs(turn) < 0.5f ? turn * m_wheelHalfTrack : 0.0f;		// a jump (teleport, first frame) is not a turn
	m_travelLeft = along - spin;		// turning left: the left track runs back, the right one forward
	m_travelRight = along + spin;
}

//-------------------------------------------------------------------------------------------------
/** Turns the wheels by the travel of their track since the last logic frame (trackTravel). */
void W3DTankDraw::turnWheels()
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
void W3DTankDraw::onRenderObjRecreated(void)
{
	updateTreadObjects();
}

//-------------------------------------------------------------------------------------------------
/** Map behavior states into W3D animations. */
//-------------------------------------------------------------------------------------------------
void W3DTankDraw::doDrawModule(const Matrix3D* transformMtx)
{
	W3DModelDraw::doDrawModule(transformMtx);

	const Real DEBRIS_THRESHOLD = 0.00001f;

	if (getRenderObject() == NULL) return;
	if (getRenderObject() != m_prevRenderObj) {
		updateTreadObjects();
	}

	// get object from logic
	Object *obj = getDrawable()->getObject();
	if (obj == NULL)
		return;

	// get object physics state
	PhysicsBehavior *physics = obj->getPhysics();
	if (physics == NULL)
		return;

	const Coord3D *vel = physics->getVelocity();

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

	if (m_treadDebrisLeft)
	{
		m_treadDebrisLeft->setVelocityMultiplier( &velMult );
		m_treadDebrisLeft->setBurstCountMultiplier( velMult.z );
	}
	if (m_treadDebrisRight)
	{
		m_treadDebrisRight->setVelocityMultiplier( &velMult );
		m_treadDebrisRight->setBurstCountMultiplier( velMult.z );
	}

	trackTravel(obj, physics);

	// Tracks of modelled links (remake assets): the model carries each track several times, every link a step further
	// towards the next one, and draws the step it is told.
	if (getRenderObject()->Class_ID() == RenderObjClass::CLASSID_HLOD && static_cast<HLodClass *>(getRenderObject())->Get_Mesh_Step_Count() > 0
		&& obj->getAIUpdateInterface() != NULL)
	{
		HLodClass *hlod = static_cast<HLodClass *>(getRenderObject());
		if (m_linkPitch > 0.0f)
		{
			// by the distance each track ran (measured link pitch): the links stand on the ground as the tank moves
			const Real slot0 = (m_stepSlot0Left ? m_travelLeft : m_travelRight) / m_linkPitch;
			const Real slot1 = (m_stepSlot0Left ? m_travelRight : m_travelLeft) / m_linkPitch;
			hlod->Set_Mesh_Step(0, hlod->Get_Mesh_Step(0) + slot0 - WWMath::Floor(hlod->Get_Mesh_Step(0) + slot0));
			hlod->Set_Mesh_Step(1, hlod->Get_Mesh_Step(1) + slot1 - WWMath::Floor(hlod->Get_Mesh_Step(1) + slot1));
		}
		else
		{
			const Real maxSpeed = obj->getAIUpdateInterface()->getCurLocomotorSpeed();
			const Real fraction = maxSpeed > 0.0f ? physics->getVelocityMagnitude() / maxSpeed : 0.0f;
			const PhysicsTurningType turn = physics->getTurning();
			Real left = 0.0f, right = 0.0f;
			if (turn != TURN_NONE && fraction < getW3DTankDrawModuleData()->m_treadPivotSpeedFraction)
			{
				Coord3D dir;
				obj->getUnitDirectionVector2D(dir);
				if (fabs(1.0f - (dir.x * m_lastStepDirection.x + dir.y * m_lastStepDirection.y)) > 0.00001f)
				{
					left = turn == TURN_NEGATIVE ? 0.15f : -0.15f;		// turning right: the left track runs forward
					right = -left;
				}
				m_lastStepDirection = dir;
			}
			else if (physics->isMotive() && fraction > 0.05f)
			{
				Coord3D dir;
				obj->getUnitDirectionVector2D(dir);
				const Real forward = (vel->x * dir.x + vel->y * dir.y) >= 0.0f ? 1.0f : -1.0f;
				left = right = forward * 0.25f * MIN(fraction, 1.0f);
			}
			hlod->Set_Mesh_Step(0, hlod->Get_Mesh_Step(0) + left - WWMath::Floor(hlod->Get_Mesh_Step(0) + left));
			hlod->Set_Mesh_Step(1, hlod->Get_Mesh_Step(1) + right - WWMath::Floor(hlod->Get_Mesh_Step(1) + right));
		}
	}

	turnWheels();

	// Remake belts with a measured tile: scrolled by the distance their track ran (as the wheels turn), so the belt stands on the ground
	for (Int i = 0; i < m_treadCount; ++i)
		if (m_treads[i].m_tileLength != 0.0f)
		{
			const Real travel = m_treads[i].m_onLeft ? m_travelLeft : m_travelRight;
			Real offset_u = m_treads[i].m_materialSettings.customUVOffset.X - travel / m_treads[i].m_tileLength;
			offset_u = offset_u - WWMath::Floor(offset_u);
			m_treads[i].m_materialSettings.customUVOffset.Set(offset_u, 0);
		}

	//Update movement of treads
	if (m_treadCount && obj->getAIUpdateInterface() != NULL)
	{
		PhysicsTurningType turn=physics->getTurning();
		Real offset_u;
		Real treadScrollSpeed=treadScrollRate(getW3DTankDrawModuleData());
		TreadObjectInfo *pTread=m_treads;
		Real maxSpeed=obj->getAIUpdateInterface()->getCurLocomotorSpeed();

		//For optimization sake, we only do complex tread scrolling when tank
		//is mostly stationary and turning
		if (turn != TURN_NONE && maxSpeed > 0.0f && physics->getVelocityMagnitude()/maxSpeed < getW3DTankDrawModuleData()->m_treadPivotSpeedFraction)
		{
				//Check if we have turned enough since last draw to require animation
				Coord3D dir;
				obj->getUnitDirectionVector2D(dir);
				Real angleToGoal = dir.x * m_lastDirection.x + dir.y * m_lastDirection.y;

				if (fabs(1.0f-angleToGoal) > 0.00001f)	//check if difference in angle cosines is greater than some cutoff.
				{
					if (turn == TURN_NEGATIVE)	//turning right
						updateTreadPositions(-treadScrollSpeed);
					else	//turning left
						updateTreadPositions(treadScrollSpeed);
				}
				m_lastDirection=dir;	//update for next frame
		}
		else
		if (physics->isMotive() && maxSpeed > 0.0f && physics->getVelocityMagnitude()/maxSpeed >= getW3DTankDrawModuleData()->m_treadDriveSpeedFraction)
		{	//do simple scrolling based only on speed when tank is moving straight at high speed.
			//we stop scrolling when tank slows down to reduce the appearance of sliding
			//tread scrolling speed was not directly tied into tank velocity because it looked odd
			//under certain situations when tank moved sideways.
			for (Int i=0; i<m_treadCount; i++)
			{
				if (pTread->m_tileLength != 0.0f)	// a remake belt: scrolled by its track's travel above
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
void W3DTankDraw::crc( Xfer *xfer )
{

	// extend base class
	W3DModelDraw::crc( xfer );

}  // end crc

// ------------------------------------------------------------------------------------------------
/** Xfer method
	* Version Info:
	* 1: Initial version */
// ------------------------------------------------------------------------------------------------
void W3DTankDraw::xfer( Xfer *xfer )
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
void W3DTankDraw::loadPostProcess( void )
{

	// extend base class
	W3DModelDraw::loadPostProcess();

	// toss any existing ones and re-create 'em (since this module expects 'em to always be around)
	tossEmitters();
	createEmitters();

}  // end loadPostProcess
