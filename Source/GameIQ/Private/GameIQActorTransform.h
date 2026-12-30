// Copyright Buckley Builds LLC. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkeletalMeshSocket.h"
#include "Engine/SkinnedAsset.h"
#include "ReferenceSkeleton.h"

/**
 * World transform of an actor whose level is loaded but not initialised (every level the build reads).
 * ComponentToWorld is transient and only computed when a component registers, so GetActorLocation()
 * returns 0,0,0 there. This composes the saved relative transforms up the attach chain (also into other
 * actors) by the rules of USceneComponent::CalcNewComponentToWorld, and changes nothing.
 * Limits: a skeletal socket uses the reference pose, not an animated one, and a virtual bone (or a
 * socket on one) counts as the mesh component itself; the contents of a level
 * instance are placed in their own level's space, not where a parent level puts the instance.
 */
namespace GameIQActorTransform
{
	inline FTransform WorldTransform(const USceneComponent* Comp)
	{
		if (!Comp) { return FTransform::Identity; } // no root: the engine reports the origin too
		if (Comp->IsRegistered()) { return Comp->GetComponentTransform(); }

		const FTransform Relative = Comp->GetRelativeTransform();
		const USceneComponent* Parent = Comp->GetAttachParent();
		if (!Parent) { return Relative; }

		const FName Socket = Comp->GetAttachSocketName();
		FTransform SocketToParent = FTransform::Identity;
		const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(Parent);
		if (!Skinned || Skinned->IsRegistered()) { SocketToParent = Parent->GetSocketTransform(Socket, RTS_Component); }
		else if (const USkinnedAsset* Mesh = Skinned->GetSkinnedAsset())
		{
			// No bone transforms yet: take the reference pose. GetComposedRefPoseMatrix finds virtual bones by
			// name too, but its array holds the raw bones only and it does not check the index.
			const FReferenceSkeleton& Skeleton = Mesh->GetRefSkeleton();
			int32 Bone = Skeleton.FindBoneIndex(Socket);
			const USkeletalMeshSocket* MeshSocket = Bone == INDEX_NONE ? Mesh->FindSocket(Socket) : nullptr;
			if (MeshSocket) { Bone = Skeleton.FindBoneIndex(MeshSocket->BoneName); }
			if (Bone != INDEX_NONE && Bone < Skeleton.GetRawBoneNum()) { SocketToParent = FTransform(Mesh->GetComposedRefPoseMatrix(Socket)); }
		}

		FTransform World = Relative * (SocketToParent * WorldTransform(Parent));
		if (Comp->IsUsingAbsoluteLocation()) { World.CopyTranslation(Relative); }
		if (Comp->IsUsingAbsoluteRotation()) { World.CopyRotation(Relative); }
		if (Comp->IsUsingAbsoluteScale()) { World.CopyScale3D(Relative); }
		return World;
	}
}
