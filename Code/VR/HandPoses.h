#pragma once

struct ISkeletonPose;

void ApplyHandPose(int side, ISkeletonPose* skeleton, float openToClosed);
bool ApplyVanillaGrenadeGrip(int side, ISkeletonPose* skeleton, ISkeletonPose* grenadeSkeleton);
