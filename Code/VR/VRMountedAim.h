#pragma once

// Angles in radians in the mount frame. Positive yaw turns left, positive pitch raises the barrel.
struct VRMountedAim
{
	Vec2 angle = Vec2(ZERO);
	Vec2 velocity = Vec2(ZERO);
	float bodyYaw = 0.f;
	float handSensitivity = 1.f;
	float followRate = 22.f;
	float minYaw = 0.f, maxYaw = 0.f;
	float minPitch = -gf_PI / 2, maxPitch = gf_PI / 2;
	Vec3 gripStart = Vec3(ZERO);
	Vec3 handles = Vec3(ZERO);
	Vec3 leverStart = Vec3(ZERO);

	Vec2 RelativeAim() const { return Vec2(angle.x - bodyYaw, angle.y); }

	static bool CanGrab(const Vec3& hand, const Vec3& handle, const Vec3& other)
	{
		// The grab volumes overlap on the two closely spaced handles.
		const float distance = hand.GetDistance(handle);
		return distance <= 0.13f && distance <= hand.GetDistance(other);
	}

	void Regrip(const Vec3& center)
	{
		gripStart = center;
		const Vec2 relative = RelativeAim();
		leverStart = Matrix33::CreateRotationZ(relative.x) * Matrix33::CreateRotationX(relative.y) * handles;
		velocity.zero();
	}

	Vec2 HandTarget(const Vec3& center) const
	{
		// Moving the rear handles right turns the muzzle left. Measure from the
		// original grip even beyond the stop, so the real hands must come back to it.
		const Vec3 lever = leverStart + (center - gripStart) * handSensitivity;
		// Invert the two pivot rotations. The handles sit above the pitch axle.
		// Stop a controller crossing the pivot from flipping the aim by 180 degrees.
		const float back = max(0.01f, -lever.y);
		const float yaw = cry_atan2f(lever.x, back);
		const float pitch = cry_atan2f(handles.z, -handles.y)
			- cry_atan2f(lever.z, sqrtf(lever.x * lever.x + back * back));
		const float reach = DEG2RAD(35.f);
		return Vec2(clamp_tpl(yaw, -reach, reach), clamp_tpl(pitch, minPitch, maxPitch));
	}

	void Turn(float step)
	{
		if (minYaw < maxYaw)
			step = clamp_tpl(step, minYaw - angle.x, maxYaw - angle.x);
		bodyYaw += step;
		angle.x += step;
		// Keep the relative angle continuous through the back of a free turret.
		if (minYaw >= maxYaw && fabsf(bodyYaw) > gf_PI)
		{
			const float wrap = bodyYaw > 0 ? -gf_PI2 : gf_PI2;
			bodyYaw += wrap;
			angle.x += wrap;
		}
	}

	void Follow(Vec2 target, float dt)
	{
		target.x += bodyYaw;
		if (minYaw < maxYaw)
			target.x = clamp_tpl(target.x, minYaw, maxYaw);
		target.y = clamp_tpl(target.y, minPitch, maxPitch);
		// Exact critically damped response. Only hand motion has inertia. A snap
		// turn moves gun and camera together without a smooth tail in the headset.
		const float decay = expf(-followRate * dt);
		const Vec2 offset = angle - target;
		const Vec2 slope = velocity + offset * followRate;
		angle = target + (offset + slope * dt) * decay;
		velocity = (velocity - slope * (followRate * dt)) * decay;
		if (minYaw < maxYaw && (angle.x < minYaw || angle.x > maxYaw))
		{
			angle.x = clamp_tpl(angle.x, minYaw, maxYaw);
			velocity.x = 0.f;
		}
		if (angle.y < minPitch || angle.y > maxPitch)
		{
			angle.y = clamp_tpl(angle.y, minPitch, maxPitch);
			velocity.y = 0.f;
		}
	}
};
