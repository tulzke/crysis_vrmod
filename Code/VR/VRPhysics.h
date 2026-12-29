#pragma once

namespace VRPhysics
{
	constexpr int Solids = ent_static | ent_terrain | ent_rigid | ent_sleeping_rigid | ent_living;
	constexpr float PalmRadius = 0.075f;
	constexpr float BarrelRadius = 0.05f;
	constexpr float Clearance = 0.003f;

	inline bool SweepSphere(const Vec3& from, const Vec3& delta, float radius, IPhysicalEntity** skip, int count,
		float& distance, Vec3* normal = nullptr)
	{
		if (delta.len2() < 1e-8f)
			return false;

		primitives::sphere sphere;
		sphere.center = from;
		sphere.r = radius;
		geom_contact* contact = nullptr;
		distance = gEnv->pPhysicalWorld->PrimitiveWorldIntersection(sphere.type, &sphere, delta, Solids,
			&contact, 0, geom_colltype0 | geom_colltype_player, nullptr, nullptr, 0, skip, count);
		// A contact buffer alone is not a hit. Never read its normal on a zero-distance sweep.
		if (!contact || !(distance > 0.f && distance <= delta.GetLength()))
			return false;
		if (normal)
			*normal = contact->n;
		return true;
	}

	// Project only the blocked part of the movement onto the contact plane.
	inline Vec3 Reach(const Vec3& from, Vec3 target, float radius, IPhysicalEntity** skip, int count)
	{
		for (int i = 0; i < 3; ++i)
		{
			const Vec3 delta = target - from;
			float distance;
			Vec3 normal;
			if (!SweepSphere(from, delta, radius, skip, count, distance, &normal))
				return target;

			const Vec3 direction = delta.GetNormalizedSafe();
			const Vec3 stop = from + direction * max(0.f, distance - Clearance);
			if (i == 2 || normal.NormalizeSafe() < 0.001f)
				return stop;
			if (normal.Dot(direction) > 0.f)
				normal = -normal;
			const Vec3 contact = from + direction * distance;
			target += normal * ((contact - target).Dot(normal) + Clearance);
		}
		return target;
	}

	struct WeaponShape
	{
		Vec3 grip = Vec3(ZERO);
		Vec3 rear = Vec3(ZERO);
		Vec3 tip = Vec3(ZERO);

		Lineseg GripAxis() const { return Lineseg(grip, grip); }
		Lineseg BarrelAxis() const { return Lineseg(rear, tip); }

		void Translate(const Vec3& offset)
		{
			grip += offset;
			rear += offset;
			tip += offset;
		}
	};

	// Sweep matching points of the rigid weapon between poses. In particular, when
	// lowering a barrel onto a fence, the approach is from above, not from the grip.
	inline Vec3 MoveWeapon(const WeaponShape& previous, const WeaponShape& target, IPhysicalEntity** skip, int count)
	{
		const float length = target.tip.GetDistance(target.rear);
		const int intervals = min(32, int(ceilf(length / (1.4f * BarrelRadius))));
		Vec3 offset(ZERO);
		for (int pass = 0; pass < 3; ++pass)
		{
			Vec3 correction(ZERO);
			auto sweep = [&](const Vec3& start, const Vec3& end, float radius)
			{
				const Vec3 delta = end + offset - start;
				float distance;
				Vec3 normal;
				if (!SweepSphere(start, delta, radius, skip, count, distance, &normal))
					return;
				const Vec3 direction = delta.GetNormalizedSafe();
				normal = normal.GetNormalizedSafe(-direction);
				if (normal.Dot(direction) > 0.f)
					normal = -normal;

				// Follow the surface normal even when the player tilts the barrel.
				// Keep the deepest correction so parallel contacts don't add up.
				const float depth = Clearance + normal.Dot(direction * distance - delta);
				const Vec3 blocked = normal * depth;
				if (blocked.len2() > correction.len2())
					correction = blocked;
			};
			sweep(previous.grip, target.grip, PalmRadius);
			for (int i = 0; intervals && i <= intervals; ++i)
			{
				const float t = float(i) / intervals;
				sweep(Vec3::CreateLerp(previous.rear, previous.tip, t),
					Vec3::CreateLerp(target.rear, target.tip, t), BarrelRadius);
			}
			if (correction.IsZero())
				break;
			offset += correction;
		}
		return offset;
	}

	inline Vec3 ClosestAxisDelta(Lineseg a, Lineseg b)
	{
		const Vec3 da = a.end - a.start, db = b.end - b.start;
		float u, v;
		if (da.Cross(db).len2() > 1e-6f * da.len2() * db.len2())
		{
			Distance::Lineseg_LinesegSq(a, b, &u, &v);
			return a.GetPoint(u) - b.GetPoint(v);
		}

		// Near parallel, the segment solver can jump between opposite ends of
		// the barrels. Endpoint projections also cover a grip's zero length.
		Vec3 delta = a.start - b.start;
		auto project = [&](const Vec3& point, Lineseg axis, float sign)
		{
			float t;
			if (Distance::Point_LinesegSq(point, axis, t) < delta.len2())
				delta = (point - axis.GetPoint(t)) * sign;
		};
		project(a.start, b, 1.f);
		project(a.end, b, 1.f);
		project(b.start, a, -1.f);
		project(b.end, a, -1.f);
		return delta;
	}

	// Advance both capsules to their first contact plane. A continuous barrel
	// lets a muzzle slide along another pistol without catching between samples.
	inline bool PistolContact(const WeaponShape& fromA, const WeaponShape& a,
		const WeaponShape& fromB, const WeaponShape& b, const Vec3& fallback, Vec3& offsetA, Vec3& offsetB)
	{
		constexpr float gripRadius = 0.055f, barrelRadius = 0.03f;
		float deepest = 0.f;
		auto test = [&](const Lineseg& startA, const Lineseg& endA, const Lineseg& startB, const Lineseg& endB, float radius)
		{
			float t = 0.f;
			for (int i = 0; i < 8; ++i)
			{
				// Use a common origin near the hands to retain precision on large maps.
				auto interpolate = [&](const Lineseg& start, const Lineseg& end)
				{
					return Lineseg(Vec3::CreateLerp(start.start - a.grip, end.start - a.grip, t),
						Vec3::CreateLerp(start.end - a.grip, end.end - a.grip, t));
				};
				Vec3 normal = ClosestAxisDelta(interpolate(startA, endA), interpolate(startB, endB));
				const float gap = normal.NormalizeSafe(fallback) - radius;
				auto extent = [&](const Lineseg& axis, const Vec3& n)
				{
					return min((axis.start - a.grip).Dot(n), (axis.end - a.grip).Dot(n));
				};
				const float limitA = extent(endA, normal), limitB = extent(endB, -normal);
				const float depth = radius - limitA - limitB;
				if (depth <= 0.f)
					return; // The plane separates both parts for the rest of the sweep.
				if (gap > 0.0001f && i < 7)
				{
					t += (1.f - t) * gap / (gap + depth);
					continue;
				}
				if (depth <= deepest)
					return;
				deepest = depth;
				// A stationary gun only yields if its partner is pinned against a wall.
				const float pushA = max(0.f, extent(startA, normal) - limitA);
				const float pushB = max(0.f, extent(startB, -normal) - limitB);
				const float share = pushA + pushB > 1e-5f ? pushA / (pushA + pushB) : 0.5f;
				offsetA = normal * ((depth + Clearance) * share);
				offsetB = normal * ((depth + Clearance) * (share - 1.f));
				return;
			}
		};
		test(fromA.GripAxis(), a.GripAxis(), fromB.GripAxis(), b.GripAxis(), 2.f * gripRadius);
		test(fromA.GripAxis(), a.GripAxis(), fromB.BarrelAxis(), b.BarrelAxis(), gripRadius + barrelRadius);
		test(fromA.BarrelAxis(), a.BarrelAxis(), fromB.GripAxis(), b.GripAxis(), gripRadius + barrelRadius);
		test(fromA.BarrelAxis(), a.BarrelAxis(), fromB.BarrelAxis(), b.BarrelAxis(), 2.f * barrelRadius);
		return deepest > 0.f;
	}

	// The palm moves in weapon space. Use the first side touched even when a fast
	// controller movement crosses the entire weapon in one tracking sample.
	inline Vec3 SlidePalm(const Vec3& previous, const Vec3& target, const Lineseg& part, float radius, int side)
	{
		float along;
		Vec3 point = target;
		const Vec3 movement = target - previous;
		if (movement.len2() > 1e-8f && Distance::Point_LinesegSq(previous, part, along) >= sqr(radius))
		{
			float t = 0.f;
			if (Distance::Lineseg_LinesegSq(Lineseg(previous, target), part, &t, &along) >= sqr(radius))
				return target;
			float lo = 0.f, hi = t;
			for (int i = 0; i < 10; ++i)
			{
				const float mid = (lo + hi) * 0.5f;
				if (Distance::Point_LinesegSq(previous + movement * mid, part, along) < sqr(radius))
					hi = mid;
				else
					lo = mid;
			}
			point = previous + movement * lo;
		}
		else if (Distance::Point_LinesegSq(target, part, along) >= sqr(radius))
			return target;

		Distance::Point_LinesegSq(point, part, along);
		const Vec3 center = part.start + (part.end - part.start) * along;
		Vec3 normal = point - center;
		if (normal.NormalizeSafe() < 0.0001f)
			normal = Vec3(side ? 1.f : -1.f, 0, 0);
		return target + normal * max(0.f, radius + Clearance - (target - center).Dot(normal));
	}

	// Work in the magazine's own axes so pitching the rifle doesn't enlarge its bounds.
	inline Vec3 SlidePalmBox(const Vec3& previous, const Vec3& target, const QuatT& socket, AABB bounds, float radius)
	{
		const QuatT inverse = socket.GetInverted();
		const Vec3 from = inverse * previous;
		Vec3 to = inverse * target;
		bounds.Expand(Vec3(radius, radius, radius));
		Vec3 hit;
		if (bounds.IsContainPoint(from))
		{
			// A newly seated magazine can appear around a stationary palm.
			if (!bounds.IsContainPoint(to))
				return target;
			hit = from;
		}
		else if ((to - from).len2() < 1e-8f || !Intersect::Lineseg_AABB(Lineseg(from, to), bounds, hit))
			return target;

		const Vec3 center = bounds.GetCenter();
		const Vec3 depth = bounds.GetSize() * 0.5f - (hit - center).abs();
		int axis = depth.x < depth.y ? 0 : 1;
		if (depth.z < depth[axis])
			axis = 2;
		to[axis] = hit[axis] < center[axis] ? bounds.min[axis] - Clearance : bounds.max[axis] + Clearance;
		return socket * to;
	}
}
