// Copyright Buckley Builds LLC. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/MeshComponent.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInterface.h"
#include "UObject/UnrealType.h"

/**
 * Materials an actor sets on its own mesh components: per-slot overrides (`OverrideMaterials`, or
 * `BaseMaterials` on dynamic mesh components), the overlay material and per-slot overlay materials. These are the actor's choices, stored in the actor
 * (its level or its One-File-Per-Actor package), not in the mesh, so neither the mesh's `uses-material`
 * edges nor the Asset Registry pass (which skips __ExternalActors__) can name the actor as their user.
 * The mesh's own slot materials are not listed here: a null override slot means the mesh's material.
 */
namespace GameIQActorMaterials
{
	struct FEntry
	{
		FString Component;                    // component name, e.g. StaticMeshComponent0
		const TCHAR* Kind = TEXT("");         // "material-override" or "overlay-material"
		int32 Slot = INDEX_NONE;              // material slot; INDEX_NONE for the component-wide overlay
		UMaterialInterface* Material = nullptr;
	};

	/** Every non-null material set on the actor's mesh components that Keep() accepts, components
	 *  sorted by name (OwnedComponents is a set), then slot order. Keep is the caller's scope rule.
	 *  Reads the component's own arrays only: GetMaterial / GetMaterialSlotsOverlayMaterial would fall
	 *  back to the mesh asset's defaults, which are the mesh's choice, not the actor's. */
	template <typename FKeep>
	TArray<FEntry> Collect(const AActor* Actor, FKeep&& Keep)
	{
		TArray<FEntry> Out;
		if (!Actor) { return Out; }
		TArray<UMeshComponent*> Comps;
		Actor->GetComponents(Comps);
		Comps.Sort([](const UMeshComponent& A, const UMeshComponent& B) { return A.GetName() < B.GetName(); });
		for (const UMeshComponent* Comp : Comps)
		{
			if (!Comp) { continue; }
			const FString CompName = Comp->GetName();
			auto Add = [&](UMaterialInterface* Mat, const TCHAR* Kind, int32 Slot)
			{
				if (Mat && Keep(Mat)) { Out.Add({ CompName, Kind, Slot, Mat }); }
			};
			for (int32 Slot = 0; Slot < Comp->OverrideMaterials.Num(); ++Slot)
			{
				Add(Comp->OverrideMaterials[Slot].Get(), TEXT("material-override"), Slot);
			}
			// UBaseDynamicMeshComponent keeps its slots in its own BaseMaterials array. Read by name:
			// that saves a dependency on GeometryFramework for one property.
			const FArrayProperty* Base = FindFProperty<FArrayProperty>(Comp->GetClass(), TEXT("BaseMaterials"));
			const FObjectPropertyBase* BaseItem = Base ? CastField<FObjectPropertyBase>(Base->Inner) : nullptr;
			if (BaseItem && BaseItem->PropertyClass->IsChildOf(UMaterialInterface::StaticClass()))
			{
				FScriptArrayHelper Slots(Base, Base->ContainerPtrToValuePtr<void>(Comp));
				for (int32 Slot = 0; Slot < Slots.Num(); ++Slot)
				{
					Add(Cast<UMaterialInterface>(BaseItem->GetObjectPropertyValue(Slots.GetRawPtr(Slot))), TEXT("material-override"), Slot);
				}
			}
			Add(Comp->OverlayMaterial.Get(), TEXT("overlay-material"), INDEX_NONE);
			const TArray<TObjectPtr<UMaterialInterface>>& SlotOverlays = Comp->GetComponentMaterialSlotsOverlayMaterial();
			for (int32 Slot = 0; Slot < SlotOverlays.Num(); ++Slot)
			{
				Add(SlotOverlays[Slot].Get(), TEXT("overlay-material"), Slot);
			}
		}
		return Out;
	}
}
