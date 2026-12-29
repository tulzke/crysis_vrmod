#pragma once

struct ISkeletonPose;

void ApplyHandPose(int side, ISkeletonPose* skeleton, float openToClosed);
void ApplyPointingPose(int side, ISkeletonPose& skeleton);
void ApplyPinchPose(int side, ISkeletonPose& skeleton, float blend, float grip);
void GetPinchContacts(int side, Vec3& thumb, Vec3& index);
void GetPointingHandJoints(int side, Vec3 (&joints)[5][4]);
void GetClosedHandContacts(int side, Vec3& index, Vec3& pinky);
bool ApplyVanillaGrenadeGrip(int side, ISkeletonPose* skeleton, ISkeletonPose* grenadeSkeleton);
bool ApplyStockHandFingers(int side, ISkeletonPose& target, ISkeletonPose& source);
bool GetMirroredPistolSupport(ISkeletonPose& rightModel, ISkeletonPose& leftModel, QuatT& wrist, Vec3& grabPoint);
void ApplyMirroredHandFingers(int sourceSide, ISkeletonPose& source, ISkeletonPose& target);
