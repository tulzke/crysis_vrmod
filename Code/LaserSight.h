#pragma once

#include "Actor.h"
#include "Item.h"

namespace LaserSight
{
	inline bool Trace(CItem& weapon, const Vec3& origin, const Vec3& ray, ray_hit& hit)
	{
		const int flags = ((geom_colltype_ray | geom_colltype14) << rwi_colltype_bit)
			| rwi_colltype_any | (10 & rwi_pierceability_mask);
		IEntity* owner = weapon.GetOwner();
		return gEnv->pPhysicalWorld->RayWorldIntersection(origin, ray, ent_all, flags, &hit, 1,
			owner ? owner->GetPhysics() : nullptr, weapon.GetEntity()->GetPhysics()) > 0 && hit.dist >= 0.f;
	}

	inline void UpdateDot(CItem& weapon, IEntity& entity, int slot, const ray_hit* hit, const Vec3& direction)
	{
		IParticleEmitter* emitter = entity.GetParticleEmitter(slot);
		if (!emitter)
			return;

		// Hide is virtual. Always restore the emitter on a hit, even if its render
		// flags don't reflect the previous Hide(true).
		emitter->Hide(!hit);
		if (!hit)
			return;

		// A ray offset gives almost no clearance at grazing angles.
		Vec3 normal = hit->n.GetNormalizedSafe(-direction);
		if (normal.Dot(direction) > 0.f)
			normal = -normal;
		const Vec3 position = hit->pt + normal * min(0.005f, hit->dist * 0.5f);
		float scale = clamp_tpl(hit->dist * 0.5f, 0.35f, 1.f);
		const bool onWeapon = &entity == weapon.GetEntity();
		CActor* owner = weapon.GetOwnerActor();
		const SActorParams* params = owner ? owner->GetActorParams() : nullptr;
		if (params)
			scale *= onWeapon ? params->viewFoVScale : max(0.3f, params->viewFoVScale);

		const Vec3 size(scale, scale, scale);
		if (onWeapon)
		{
			const Matrix34 world = Matrix34::CreateScale(size, position);
			entity.SetSlotLocalTM(slot, entity.GetWorldTM().GetInverted() * world);
		}
		else
		{
			// Keep the LAM hit in world space and apply particle scale to its slot.
			entity.SetWorldTM(Matrix34::CreateTranslationMat(position));
			entity.SetSlotLocalTM(slot, Matrix34::CreateScale(size));
		}
	}
}
