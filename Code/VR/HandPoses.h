#pragma once

struct ISkeletonPose;

void ApplyHandPose(int side, ISkeletonPose* skeleton, float openToClosed);
bool ApplyVanillaGrenadeGrip(int side, ISkeletonPose* skeleton, ISkeletonPose* grenadeSkeleton);
bool GetMirroredPistolSupport(ISkeletonPose& rightModel, ISkeletonPose& leftModel, QuatT& wrist, Vec3& grabPoint);
void ApplyMirroredPistolSupportFingers(ISkeletonPose& rightModel, ISkeletonPose& leftModel);
