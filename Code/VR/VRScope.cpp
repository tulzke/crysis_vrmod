#include "StdAfx.h"
#include "VRRenderer.h"

#include "Game.h"
#include "GameCVars.h"
#include "HandPoses.h"
#include "IIndexedMesh.h"
#include "OpenXRRuntime.h"
#include "Player.h"
#include "StringUtils.h"
#include "VRManager.h"
#include "Weapon.h"

namespace
{
	IAttachment* FindScope(CWeapon& weapon, bool& sniper)
	{
		ICharacterInstance* fp = weapon.GetEntity()->GetCharacter(CItem::eIGS_FirstPerson);
		IAttachmentManager* attachments = fp ? fp->GetIAttachmentManager() : nullptr;
		if (!attachments)
			return nullptr;

		sniper = weapon.GetAccessory("SniperScope") != nullptr;
		if (sniper || weapon.GetAccessory("AssaultScope"))
		{
			if (auto* params = weapon.GetAccessoryParams(sniper ? "SniperScope" : "AssaultScope"))
				return attachments->GetInterfaceByName(params->attach_helper.c_str());
		}
		// Some weapon definitions use a different accessory class for the same model.
		for (int i = 0; i < attachments->GetAttachmentCount(); ++i)
		{
			IAttachment* attachment = attachments->GetInterfaceByIndex(i);
			IAttachmentObject* binding = attachment ? attachment->GetIAttachmentObject() : nullptr;
			IStatObj* mesh = binding ? binding->GetIStatObj() : nullptr;
			if (!mesh || !mesh->GetFilePath())
				continue;
			sniper = CryStringUtils::stristr(mesh->GetFilePath(), "scope_sniper") != nullptr;
			if (sniper || CryStringUtils::stristr(mesh->GetFilePath(), "scope_assault"))
				return attachment;
		}
		return nullptr;
	}

	bool ScopeMount(CWeapon& weapon, IAttachment* attachment, Matrix34& mount)
	{
		if (!attachment || attachment->IsAttachmentHidden() || !attachment->GetIAttachmentObject())
			return false;
		const int slot = CItem::eIGS_FirstPerson;
		IEntity* entity = weapon.GetEntity();
		ISkeletonPose* pose = entity->GetCharacter(slot)->GetISkeletonPose();
		const uint32 bone = attachment->GetBoneID();
		if (!pose || bone >= pose->GetJointCount())
			return false;
		mount = entity->GetSlotLocalTM(slot, false)
			* Matrix34(pose->GetAbsJointByID(bone) * attachment->GetAttRelativeDefault());
		return true;
	}

	// Scope_sniper_FP uses +X towards the eye and +Y up, in both levels of detail.
	bool LowDetail(IStatObj* model)
	{
		return model && model->GetFilePath() && CryStringUtils::stristr(model->GetFilePath(), "_low");
	}

	bool SniperDialCenter(CWeapon& weapon, Vec3& center)
	{
		bool sniper = false;
		IAttachment* attachment = FindScope(weapon, sniper);
		Matrix34 mount;
		if (!sniper || !ScopeMount(weapon, attachment, mount))
			return false;
		const bool low = LowDetail(attachment->GetIAttachmentObject()->GetIStatObj());
		// The cap is 26 mm across. Aim the finger pads just below its top edge.
		center = mount.TransformPoint(Vec3(low ? 0.0025f : 0.0075f, 0.063f, 0.f));
		return true;
	}

	constexpr float degreesPerStep = 15.f;
	constexpr int minZoom = 4;
	constexpr int maxZoom = 10;
	constexpr float dialTravel = (maxZoom - minZoom) * degreesPerStep;

	// Both first-person ACOG meshes place the crosshair at X=2.44 mm and
	// the narrowest rear lip at X=78.6 mm. Leave a small margin for the rim.
	constexpr float tubeLength = 0.0762f;

	Vec3 FindReticle(IStatObj& model, const Vec3& forward, const Vec3& up)
	{
		// The low-detail mesh also has glass at the rear. Anchor both
		// variants on the internal reticle so a LOD swap cannot move the tube.
		const AABB bounds = model.GetAABB();
		Vec3 center = bounds.GetCenter();
		const Vec3 half = bounds.GetSize() * 0.5f;
		auto extent = [&](const Vec3& axis)
		{
			return half.x * fabsf(axis.x) + half.y * fabsf(axis.y) + half.z * fabsf(axis.z);
		};
		center -= forward * (extent(forward) - tubeLength);
		center += up * (extent(up) - 0.020f);
		IMaterial* material = model.GetMaterial();
		IIndexedMesh* mesh = model.GetIndexedMesh(true);
		bool found = false;
		for (int i = 0; material && mesh && i < mesh->GetSubSetCount(); ++i)
		{
			const SMeshSubset& part = mesh->GetSubSet(i);
			if (part.nMatID < 0 || part.nMatID >= material->GetSubMtlCount())
				continue;
			IMaterial* sub = material->GetSubMtl(part.nMatID);
			if (sub && !stricmp(sub->GetName(), "crosshair") && part.fRadius > 0.003f && part.fRadius < 0.045f)
			{
				center = part.vCenter;
				found = true;
				break;
			}
		}
		CryLogAlways("[ACOG] %s reticle (mm): %.1f %.1f %.1f", found ? "Mesh" : "Estimated",
			center.x * 1000.f, center.y * 1000.f, center.z * 1000.f);
		return center;
	}

	// The rays through a circular aperture form a disk in slope space.
	// Intersect the two disks' bounds and the optical field before rendering.
	bool VisibleSlopes(const ScopeProjection& scope, const CCamera& view, Vec2& lo, Vec2& hi)
	{
		const Vec3 eye = scope.frame.GetInvertedFast().TransformPoint(view.GetPosition());
		if (eye.y >= scope.rear.y - 0.001f)
			return false;
		const Vec2 inner(eye.x / eye.y, eye.z / eye.y);
		const float r = scope.radius / -eye.y;
		const float distance = scope.rear.y - eye.y;
		const Vec2 rear((scope.rear.x - eye.x) / distance, (scope.rear.z - eye.z) / distance);
		const float s = scope.rearRadius / distance;
		const float field = ScopeProjection::Field;
		if ((inner - rear).GetLength() >= r + s || inner.GetLength() >= field + r || rear.GetLength() >= field + s)
			return false;
		lo = Vec2(max(-field, max(inner.x - r, rear.x - s)), max(-field, max(inner.y - r, rear.y - s)));
		hi = Vec2(min(field, min(inner.x + r, rear.x + s)), min(field, min(inner.y + r, rear.y + s)));
		return hi.x > lo.x && hi.y > lo.y;
	}

	bool ProjectPatch(const ScopeProjection& scope, const CCamera& view, Vec2 lo, Vec2 hi, Vec4& bounds)
	{
		// First-person geometry has its own near plane. Test screen bounds
		// directly instead of culling against the world's near plane.
		const Matrix33 toEye = Matrix33(view.GetMatrix()).GetTransposed() * Matrix33(scope.frame);
		const float yScale = 0.5f / tanf(0.5f * view.GetFov());
		const float xScale = yScale / view.GetProjRatio();
		bounds = Vec4(1, 1, 0, 0);
		for (int i = 0; i < 4; ++i)
		{
			const Vec3 ray = toEye * Vec3(i & 1 ? hi.x : lo.x, 1.f, i & 2 ? hi.y : lo.y);
			if (ray.y <= 0.f)
				continue;
			const float x = clamp_tpl(0.5f + ray.x * xScale / ray.y, 0.f, 1.f);
			const float y = clamp_tpl(0.5f - ray.z * yScale / ray.y, 0.f, 1.f);
			bounds.x = min(bounds.x, x);
			bounds.y = min(bounds.y, y);
			bounds.z = max(bounds.z, x);
			bounds.w = max(bounds.w, y);
		}
		return bounds.z > bounds.x && bounds.w > bounds.y;
	}
}

int VRManager::UpdateScopeDial(CPlayer* player, const bool (&down)[2], const bool (&pressed)[2], const bool (&valid)[2])
{
	auto& dial = m_scopeDial;
	if (!dial.weapon && !pressed[0] && !pressed[1])
		return -1;

	CWeapon* weapon = player ? player->GetWeapon(player->GetCurrentItemId()) : nullptr;
	const int main = GetHandSide(WEAPON_HAND);
	const int support = weapon && IsWeaponHeldOnlyByOffHand(weapon->GetEntityId()) ? 1 - main : main;
	const int side = 1 - support;
	if (!dial.weapon && !pressed[side])
		return -1;
	Vec3 center;
	if (!weapon || !g_pGameCVars->vr_acog_pip || !valid[0] || !valid[1] || !gXR->ArePosesValid()
		|| !player->CanUseVRWeaponSlots() || player->IsThirdPerson() || gEnv->pConsole->IsOpened()
		|| !IsHandHoldingWeapon(support) || IsHandHoldingWeapon(side) || IsHoldingGrenade(side)
		|| IsManualReloadHand(side) || !weapon->IsSelected() || weapon->IsBusy() || weapon->IsReloading()
		|| weapon->IsModifying() || !weapon->HasScope() || gVRRenderer->GetRenderMode() != RM_VR
		|| (dial.weapon && (dial.weapon != weapon->GetEntityId() || dial.hand != side))
		|| !SniperDialCenter(*weapon, center))
	{
		ReleaseScopeDial();
		return -1;
	}

	const float dt = min(gEnv->pTimer->GetFrameTime(), 0.05f);
	if (!pressed[side] && (!dial.held || !down[side]))
	{
		dial.held = false;
		dial.blend = max(0.f, dial.blend - dt / 0.1f);
		if (dial.blend <= 0.f)
			ReleaseScopeDial();
		return -1;
	}

	// Use the same tracked weapon and collision correction as manual reloading.
	const Matrix34 relative = GetInteractionWeaponInPlayer(*weapon, support).GetInvertedFast()
		* GetControllerWeaponTransform(side);
	const Vec3 offset = relative.GetTranslation() - center;
	if (pressed[side])
	{
		// Only the area over the cap may claim a new press. Leave the sides to the bolt.
		if (offset.z < -0.01f || offset.z > 0.11f || sqr(offset.x) + sqr(offset.y) > sqr(0.07f))
			return -1;
		dial.weapon = weapon->GetEntityId();
		dial.hand = side;
		dial.held = true;
		dial.atStop = false;
		dial.overtravel = 0.f;
		dial.angle = (weapon->GetVRSniperZoom() - minZoom) * degreesPerStep;
		dial.previous = Quat(relative);
	}
	if (offset.GetLengthSquared() > sqr(0.19f))
	{
		ReleaseScopeDial();
		return -1;
	}
	dial.blend = min(1.f, dial.blend + dt / 0.12f);
	// Project the incremental rotation onto the scope's up axis. Clockwise
	// viewed from above increases zoom, even when the rifle is canted.
	const Quat current(relative);
	Quat delta = current * dial.previous.GetInverted();
	dial.previous = current;
	if (delta.w < 0.f)
		delta = -delta;
	const float turn = -RAD2DEG(2.f * atan2f(delta.v.z, delta.w));
	const float requested = dial.angle + turn;
	dial.angle = clamp_tpl(requested, 0.f, dialTravel);

	auto click = [&](bool stop)
	{
		PlayReloadSound(*weapon, stop ? "sounds/weapons:weapon_accessories:change_firemode"
			: "sounds/interface:menu:click1");
		gXR->GetInput()->SendHapticEvent(side == 0 ? LEFT_HAND : RIGHT_HAND,
			stop ? 0.045f : 0.018f, stop ? 0.8f : 0.28f);
		dial.atStop = stop;
	};
	// Keep two degrees of hysteresis on either side of the midpoint.
	int zoom = weapon->GetVRSniperZoom();
	const float threshold = degreesPerStep * 0.5f + 2.f;
	while (fabsf(dial.angle - (zoom - minZoom) * degreesPerStep) >= threshold)
	{
		zoom += dial.angle > (zoom - minZoom) * degreesPerStep ? 1 : -1;
		weapon->SetVRSniperZoom(zoom);
		click(zoom == minZoom || zoom == maxZoom);
	}
	// A fresh grip at a limit still gives one stop click if turned outwards.
	if (requested != dial.angle)
		dial.overtravel += fabsf(requested - dial.angle);
	else if (turn != 0.f)
		dial.overtravel = 0.f;
	if (!dial.atStop && dial.overtravel >= 4.f)
		click(true);
	return side;
}

bool VRManager::GetScopeDialWrist(CWeapon& weapon, int side, QuatT& wrist) const
{
	const auto& dial = m_scopeDial;
	Vec3 center;
	if (dial.hand != side || dial.weapon != weapon.GetEntityId() || !SniperDialCenter(weapon, center))
		return false;
	Vec3 thumb, index;
	GetPinchContacts(side, thumb, index);
	// Align the gap with a diameter of the dial and keep the palm above it.
	const Vec3 gap = (index - thumb).GetNormalized();
	const Vec3 across = gap.Cross(Vec3(-0.48f, 0.f, side == 0 ? 1.f : -1.f)).GetNormalized();
	const Matrix33 pinch = Matrix33::CreateFromVectors(across, gap, across.Cross(gap));
	wrist.q = Quat::CreateRotationZ(DEG2RAD(dialTravel * 0.5f - dial.angle)) * Quat(pinch).GetInverted();
	wrist.t = center - wrist.q * ((thumb + index) * 0.5f);
	return true;
}

bool VRRenderer::UsesScopeLens(CWeapon& weapon) const
{
	bool sniper;
	return g_pGameCVars->vr_acog_pip && FindScope(weapon, sniper);
}

CWeapon* VRRenderer::PrepareScope()
{
	if (!g_pGameCVars->vr_acog_pip || !gXR->ArePosesValid() || m_binocularsActive
		|| SAFE_MENU_FUNC_RET(IsMenuActive()) || GetRenderMode() != RM_VR
		|| g_pGame->GetIGameFramework()->GetIViewSystem()->IsPlayingCutScene())
		return nullptr;

	CPlayer* player = gVR->GetLocalPlayer();
	if (!player || player->GetLinkedVehicle() || player->GetActorStats()->mountedWeaponID || player->IsThirdPerson())
		return nullptr;
	CWeapon* weapon = player->GetWeapon(player->GetCurrentItemId());
	if (!weapon || !weapon->HasScope() || weapon->IsModifying())
		return nullptr;
	IEntity* entity = weapon->GetEntity();
	const int slot = CItem::eIGS_FirstPerson;
	if (entity->IsHidden() || !(entity->GetSlotFlags(slot) & ENTITY_SLOT_RENDER))
		return nullptr;
	IAttachment* attachment = FindScope(*weapon, m_scope.sniper);
	Matrix34 localMount;
	if (!ScopeMount(*weapon, attachment, localMount))
		return nullptr;
	const Matrix34& gun = entity->GetWorldTM();
	const Matrix34 mount = gun * localMount;
	IStatObj* model = attachment->GetIAttachmentObject()->GetIStatObj();
	Vec3 lens;
	float depth = tubeLength;
	if (m_scope.sniper)
	{
		// Rear glass spans 27.1 mm. Place the virtual field stop inside the tube.
		const bool low = LowDetail(model);
		depth = 0.060f;
		lens = mount.TransformPoint(Vec3((low ? 0.1107f : 0.1139f) - depth, 0.02837f, low ? 0.00015f : 0.00007f));
		m_scope.radius = 0.014f;
		m_scope.rearRadius = 0.0133f;
		m_scope.zoom = float(weapon->GetVRSniperZoom());
	}
	else
	{
		if (model && model != m_scopeModel)
		{
			const Matrix33 axes = Matrix33(localMount).GetTransposed();
			m_scopeCenter = FindReticle(*model, axes.GetColumn1(), axes.GetColumn2());
			m_scopeModel = model;
		}
		const Vec3 center = model ? mount.TransformPoint(m_scopeCenter)
			: mount.GetTranslation() + gun.TransformVector(Vec3(0, 0.016f, 0.03f));
		const Vec3 correction(g_pGameCVars->vr_acog_right_mm, g_pGameCVars->vr_acog_forward_mm, g_pGameCVars->vr_acog_up_mm);
		lens = center + gun.TransformVector(correction * 0.001f);
		m_scope.radius = 0.001f * clamp_tpl(g_pGameCVars->vr_acog_radius_mm, 5.f, 12.f);
		m_scope.rearRadius = 0.0102f;
		m_scope.zoom = 3.5f;
	}

	// Use the same aim ray as CSingle, zeroed at 100 m. Keep weapon roll.
	Vec3 origin, direction;
	weapon->GetFiringOriginAndDirection(origin, direction);
	const Vec3 forward = (origin + direction * 100.f - lens).GetNormalized();
	const Vec3 right = forward.Cross(gun.GetColumn2()).GetNormalized();
	m_scope.frame.SetFromVectors(right, forward, right.Cross(forward), lens);
	const Vec3 rearAxis = model && mount.GetColumn0().Dot(forward) < -0.95f ? mount.GetColumn0() : -forward;
	m_scope.rear = m_scope.frame.GetInvertedFast().TransformVector(rearAxis * depth);

	const Vec2i size = gVR->GetRenderSize();
	if (size.x <= 0 || size.y <= 0)
		return nullptr;
	Vec2 lo(1.f, 1.f), hi(-1.f, -1.f);
	float pixelsPerSlope = 0.f;
	for (int eye = 0; eye < 2; ++eye)
	{
		CCamera view = m_originalViewCamera;
		gVR->ModifyViewCamera(eye, view);
		Vec2 eyeLo, eyeHi;
		m_scope.visible[eye] = VisibleSlopes(m_scope, view, eyeLo, eyeHi)
			&& ProjectPatch(m_scope, view, eyeLo, eyeHi, m_scope.bounds[eye]);
		if (!m_scope.visible[eye])
			continue;
		lo = Vec2(min(lo.x, eyeLo.x), min(lo.y, eyeLo.y));
		hi = Vec2(max(hi.x, eyeHi.x), max(hi.y, eyeHi.y));
		const float facing = max(0.35f, view.GetViewdir().Dot(forward));
		pixelsPerSlope = max(pixelsPerSlope, 0.5f * size.y / (tanf(view.GetFov() * 0.5f) * facing * facing));
	}
	if (!m_scope.visible[0] && !m_scope.visible[1])
		return nullptr;

	if (m_scope.sniper)
	{
		// Same 500 m limit as the original HUD. Measure along the sight, independently of head pose.
		IPhysicalEntity* skip = player->GetEntity()->GetPhysics();
		ray_hit hit;
		m_scope.range = gEnv->pPhysicalWorld->RayWorldIntersection(lens, forward * 500.f, ent_all,
			13 & rwi_pierceability_mask, &hit, 1, &skip, skip ? 1 : 0) ? hit.dist : 0.f;
	}
	// Aim the shared pass at the visible patch. Its inverse rotation is
	// applied in the shader, keeping magnification and zero independent of LOD.
	const Vec2 mid = (lo + hi) * (0.5f / m_scope.zoom);
	const Vec3 cropForward = Vec3(mid.x, 1.f, mid.y).GetNormalized();
	const Vec3 cropRight = Vec3(1.f, -mid.x, 0.f).GetNormalized();
	const Matrix33 crop = Matrix33::CreateFromVectors(cropRight, cropForward, cropRight.Cross(cropForward));
	const float aspect = float(size.x) / size.y;
	const float span = max(0.012f, max((hi.x - lo.x) / aspect, hi.y - lo.y) * 1.06f);
	m_scope.captureSize = size;
	if (g_pGameCVars->vr_acog_adaptive)
	{
		// Supersample slightly and use hysteresis to avoid reallocating on hand jitter.
		const float demand = span * pixelsPerSlope * 1.35f;
		if (!m_scopeLod)
			m_scopeLod = 128;
		while (m_scopeLod < 1024 && demand > m_scopeLod)
			m_scopeLod *= 2;
		while (m_scopeLod > 128 && demand < m_scopeLod * 0.4f)
			m_scopeLod /= 2;
		if (m_scopeLod < size.y)
		{
			// Match the buffer's parity so the crop is centered even on odd XR sizes.
			const int w = clamp_tpl(int(m_scopeLod * aspect + 0.5f), 1, size.x);
			m_scope.captureSize = Vec2i(w + ((size.x - w) & 1), m_scopeLod + (size.y & 1));
		}
	}
	m_scope.camera = m_originalViewCamera;
	m_scope.camera.SetMatrix(Matrix34(Matrix33(m_scope.frame) * crop, lens));
	const float halfTan = span / (2.f * m_scope.zoom);
	m_scope.camera.SetFrustum(size.x, size.y, 2.f * atanf(halfTan), 0.1f, m_originalViewCamera.GetFarPlane());
	return weapon;
}
