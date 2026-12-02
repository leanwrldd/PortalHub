#pragma once

#include "CoreMinimal.h"
#include "FGRemoteCallObject.h"
#include "PortalHubRemoteCallObject.generated.h"

class AFGBuildablePortal;
class AFGBuildablePortalBase;
class AFGBuildablePortalSatellite;
class AFGCharacterPlayer;
class APlayerController;

/** One row of the destination picker, built on the server (where satellite names are always known). */
USTRUCT()
struct PORTALHUB_API FPortalHubDestination
{
	GENERATED_BODY()

	UPROPERTY()
	FText Name;

	UPROPERTY()
	float DistanceKm = 0.0f;

	/** Open (powered and heated up with the main). Closed ones are listed but can't be picked. */
	UPROPERTY()
	bool bAvailable = false;

	/** The main's own exit, where walking in would have gone without the picker. */
	UPROPERTY()
	bool bCurrentExit = false;
};

enum class EPortalHubPickState : uint8
{
	None,
	Picking,
	Dismissed
};

/**
 * The destination picker's network path. The server cancels the teleport when a player walks into a main with
 * several open satellites and asks that player's client to show the picker; the client answers with the row picked.
 * One per player controller (registered by UPortalHubGameInstanceModule); the server-side state lives on the
 * server's copy.
 */
UCLASS()
class PORTALHUB_API UPortalHubRemoteCallObject : public UFGRemoteCallObject
{
	GENERATED_BODY()

public:
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	/** Server. From the StartPortal hook. True when the teleport must be cancelled (picker shown or still open). */
	static bool InterceptTeleport(AFGCharacterPlayer* player, AFGBuildablePortalBase* source);

	static UPortalHubRemoteCallObject* Get(APlayerController* pc);

	UFUNCTION(Client, Reliable)
	void Client_OpenPicker(AFGBuildablePortal* main, const TArray<FPortalHubDestination>& destinations);

	/** Index into the destinations last sent to this player. */
	UFUNCTION(Server, Reliable)
	void Server_ChooseDestination(int32 index);

	UFUNCTION(Server, Reliable)
	void Server_CancelPicker();

private:
	bool OnEnteredMain(AFGBuildablePortal* main, TArray<AFGBuildablePortalSatellite*>&& satellites);

	/** RCOs need at least one replicated property to be replicated at all. */
	UPROPERTY(Replicated)
	bool mDummy = false;

	// Server only.
	TWeakObjectPtr<AFGBuildablePortal> mPickMain;
	TArray<TWeakObjectPtr<AFGBuildablePortalSatellite>> mPickOptions;
	EPortalHubPickState mPickState = EPortalHubPickState::None;
	double mPickOpenedAt = 0.0;
	double mLastAttemptAt = 0.0;
};
