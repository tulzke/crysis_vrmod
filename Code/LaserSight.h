#pragma once

#include "Actor.h"
#include "Item.h"

namespace LaserSight
{
	inline bool Trace(CItem& weapon, Ray muzzle, const Ray* laser, float range, ray_hit& hit, Vec3& hitDir)
	{
		if (range <= 0.f || muzzle.direction.NormalizeSafe() == 0.f)
			return false;

		const int flags = ((geom_colltype_ray | geom_colltype14) << rwi_colltype_bit)
			| rwi_colltype_any | (10 & rwi_pierceability_mask);
		IEntity* owner = weapon.GetOwner();
		IPhysicalEntity* skipOwner = owner ? owner->GetPhysics() : nullptr;
		IPhysicalEntity* skipWeapon = weapon.GetEntity()->GetPhysics();
		auto trace = [&](const Vec3& origin, const Vec3& dir, float length)
		{
			hitDir = dir;
			return gEnv->pPhysicalWorld->RayWorldIntersection(origin, dir * length, ent_all, flags,
				&hit, 1, skipOwner, skipWeapon) > 0 && hit.dist >= 0.f;
		};

		if (!laser)
			return trace(muzzle.origin, muzzle.direction, range);

		// Stop at the first obstruction, even when the muzzle clears the cover.
		constexpr float start = 2.f;
		constexpr float end = 5.f;
		// At world-scale coordinates a rounded endpoint can land on the surface
		// while the next ray starts at zero distance. Overlap the joins by 0.5 mm.
		constexpr float overlap = 0.0005f;
		const Vec3 beam = laser->direction.GetNormalizedSafe(muzzle.direction);
		if (trace(laser->origin, beam, min(start + overlap, range)))
			return true;
		if (range <= start)
			return false;

		// Measure both distances from the emitter. A long barrel must not move
		// the midpoint of the transition past 3.5 m.
		const Vec3& forward = muzzle.direction;
		const Vec3 offset = muzzle.origin - laser->origin;
		const Vec3 lateral = offset - forward * offset.Dot(forward);
		const Vec3 nearPoint = laser->origin + beam * start;
		const Vec3 farPoint = laser->origin + lateral + forward * end;
		Vec3 bridge = farPoint - nearPoint;
		const float length = bridge.NormalizeSafe();
		const float fraction = (min(end + overlap, range) - start) / (end - start);
		if (length > 0.f && trace(nearPoint, bridge, length * fraction))
		{
			// Particle size and clearance use distance along the whole sight.
			hit.dist = start + hit.dist * ((end - start) / length);
			return true;
		}
		if (range <= end || !trace(farPoint, forward, range - end))
			return false;
		hit.dist += end;
		return true;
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
