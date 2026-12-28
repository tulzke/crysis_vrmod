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

		emitter->Hide(!hit);
		if (!hit)
			return;

		// Keep the sprite just clear of the surface, even when the muzzle almost touches it.
		const Vec3 position = hit->pt - direction * min(0.005f, hit->dist * 0.5f);
		float scale = clamp_tpl(hit->dist * 0.5f, 0.35f, 1.f);
		const bool onWeapon = &entity == weapon.GetEntity();
		CActor* owner = weapon.GetOwnerActor();
		const SActorParams* params = owner ? owner->GetActorParams() : nullptr;
		if (params)
			scale *= onWeapon ? params->viewFoVScale : max(0.3f, params->viewFoVScale);

		const Vec3 size(scale, scale, scale);
		if (onWeapon)
		{
			// The LAW owns the effect slot directly.
			entity.SetSlotLocalTM(slot, entity.GetWorldTM().GetInverted() * Matrix34::CreateScale(size, position));
		}
		else
		{
			// LAM has a dedicated child entity.
			entity.SetWorldTM(Matrix34::CreateTranslationMat(position));
			entity.SetSlotLocalTM(slot, Matrix34::CreateScale(size));
		}
	}
}
