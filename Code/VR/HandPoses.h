#pragma once

struct ISkeletonPose;

void ApplyHandPose(int side, ISkeletonPose* skeleton, float openToClosed);
void ApplyPointingPose(int side, ISkeletonPose& skeleton);
Vec3 GetPointingFingertip(int side);
void GetClosedHandContacts(int side, Vec3& index, Vec3& pinky);
bool ApplyVanillaGrenadeGrip(int side, ISkeletonPose* skeleton, ISkeletonPose* grenadeSkeleton);
bool ApplyStockHandFingers(int side, ISkeletonPose& target, ISkeletonPose& source);
bool GetMirroredPistolSupport(ISkeletonPose& rightModel, ISkeletonPose& leftModel, QuatT& wrist, Vec3& grabPoint);
void ApplyMirroredHandFingers(int sourceSide, ISkeletonPose& source, ISkeletonPose& target);
