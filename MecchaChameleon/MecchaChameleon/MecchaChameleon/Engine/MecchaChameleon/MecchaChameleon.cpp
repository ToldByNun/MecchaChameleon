#include "MecchaChameleon.hpp"

#include "../../Manager/Globals/Globals.hpp"
#include "../offsets.hpp"
#include <iostream>
#include <chrono>
#include <thread>
#include <algorithm>
#include <cmath>

namespace {
	constexpr uint32_t kSupportedGameTimeDateStamp = 0x99410699;
	constexpr uint32_t kSupportedGameImageSize = 0x0AB00000;
	constexpr const char* kSupportedGameLabel = "MECCHA CHAMELEON 3.0.0 / UE5.6 CL-44394996";
}

MecchaChameleon::~MecchaChameleon() {
	stopBackgroundUpdate();
}

void MecchaChameleon::deinit() {
	stopBackgroundUpdate();
	chainResolved = false;
	gWorldAddress = 0;
	world = 0;
	names = 0;
	persistentLevel = 0;
	gameInstance = 0;
	localPlayer = 0;
	playerController = 0;
	cameraManager = 0;
	gameState = 0;
	teamOffsetsClass = 0;
	liveSurvivorsPlayerStateOffset = 0;
	huntersPlayerStateOffset = 0;
	actorCache.clear();
	actorSmoothing.clear();
	memory.detachFromProcess();
}

void MecchaChameleon::startBackgroundUpdate() {
	if (this->backgroundRunning) return;

	this->backgroundRunning = true;
	this->updateThread = std::thread(&MecchaChameleon::updateLoop, this);
}

void MecchaChameleon::stopBackgroundUpdate() {
	this->backgroundRunning = false;
	if (this->updateThread.joinable())
		this->updateThread.join();
}

void MecchaChameleon::updateLoop() {
	const auto interval = std::chrono::milliseconds(10);

	while (this->backgroundRunning) {
		update();
		std::this_thread::sleep_for(interval);
	}
}

void MecchaChameleon::getSnapshot(std::vector<TrackedActor>& outActors, FMinimalViewInfo& outViewInfo) {
	std::lock_guard<std::mutex> lock(this->dataMutex);
	outActors = this->actors;
	outViewInfo = this->viewInfo;
}

bool MecchaChameleon::init() {
	if (!memory.attachToProcess("PenguinHotel-Win64-Shipping.exe")) {
		std::cout << "[-] Failed to attach to process.\n";
		return false;
	}

	if (!this->check(memory.baseAddress, "BaseAddress")) return false;

	const uint32_t peOffset = this->memory.readMemory<uint32_t>(memory.baseAddress + 0x3C);
	const uintptr_t ntHeaders = memory.baseAddress + peOffset;
	const uint32_t peSignature = this->memory.readMemory<uint32_t>(ntHeaders);
	const uint32_t timeDateStamp = this->memory.readMemory<uint32_t>(ntHeaders + 0x08);
	const uint32_t imageSize = this->memory.readMemory<uint32_t>(ntHeaders + 0x50);
	if (peOffset < 0x40 || peOffset > 0x1000 || peSignature != 0x00004550
		|| timeDateStamp != kSupportedGameTimeDateStamp
		|| imageSize != kSupportedGameImageSize) {
		std::cerr << "[-] Unsupported game build. Overlay disabled to prevent wrong positions.\n"
			<< "    Supported: " << kSupportedGameLabel << "\n"
			<< "    Detected timestamp=0x" << std::hex << timeDateStamp
			<< " imageSize=0x" << imageSize << std::dec << "\n";
		memory.detachFromProcess();
		return false;
	}
	std::cout << "[+] Compatible game build: " << kSupportedGameLabel << "\n";

	const AobResult worldResult = this->memory.resolveAob(
		Offsets::AOBs::GWorldAOB,
		Offsets::AOBs::GWorldInstructionOffset,
		RipMode::Mov
	);
	if (!worldResult.match || !worldResult.target || !worldResult.value) {
		std::cerr << "[-] GWorld signature did not resolve for this build.\n";
		return false;
	}
	this->gWorldAddress = worldResult.target;
	this->world = worldResult.value;
	Offsets::GWorld = this->gWorldAddress;

	const AobResult namesResult = this->memory.resolveAob(
		Offsets::AOBs::GNamesAOB,
		Offsets::AOBs::GNamesInstructionOffset,
		RipMode::Lea
	);
	if (!namesResult.match || !namesResult.target || !namesResult.value) {
		std::cerr << "[-] GNames signature did not resolve for this build.\n";
		return false;
	}
	this->names = namesResult.value;
	Offsets::GNames = this->names;

	if (!resolveChain()) return false;

	validatePlayerArray();
	chainResolved = true;
	return true;
}

bool MecchaChameleon::resolvePersistentLevel() {
	this->persistentLevel = this->memory.readMemory<uintptr_t>(this->world + Offsets::SWorld::PersistentLevel);
	return this->check(this->persistentLevel, "PersistentLevel");
}

bool MecchaChameleon::resolveGameInstance() {
	this->gameInstance = this->memory.readMemory<uintptr_t>(this->world + Offsets::SWorld::OwningGameInstance);
	return this->check(this->gameInstance, "GameInstance");
}

bool MecchaChameleon::resolveLocalPlayer() {
	TArray localPlayers = this->memory.readMemory<TArray>(this->gameInstance + Offsets::SWorld::SGameInstance::LocalPlayers);
	if (!this->check(localPlayers, "LocalPlayers")) return false;

	this->localPlayer = this->memory.readMemory<uintptr_t>(localPlayers.data);
	return this->check(this->localPlayer, "LocalPlayer");
}

bool MecchaChameleon::resolvePlayerController() {
	this->playerController = this->memory.readMemory<uintptr_t>(
		this->localPlayer + Offsets::SWorld::SGameInstance::SLocalPlayers::PlayerController
	);
	return this->check(this->playerController, "PlayerController");
}

bool MecchaChameleon::tests() {
	uintptr_t pawn = this->memory.readMemory<uintptr_t>(this->playerController + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::AcknowledgedPawn);
	if (!pawn) return false;

	uintptr_t characterMovementComponent = this->memory.readMemory<uintptr_t>(pawn + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::SPawn::CharacterMovementComponent);
	if (!characterMovementComponent) return false;

	this->memory.writeMemory<float>(characterMovementComponent + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::SPawn::SCharacterMovementComponent::MaxAcceleration, 6000.0f);
	this->memory.writeMemory<float>(characterMovementComponent + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::SPawn::SCharacterMovementComponent::MaxWalkSpeed, 6000.0f);
	this->memory.writeMemory<float>(characterMovementComponent + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::SPawn::SCharacterMovementComponent::MinAnalogWalkSpeed, 6000.0f);

	return true;
}

bool MecchaChameleon::resolveCameraManager() {
	this->cameraManager = this->memory.readMemory<uintptr_t>(
		this->playerController + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::PlayerCameraManager
	);
	if (!this->check(this->cameraManager, "CameraManager")) return false;

	FMinimalViewInfo cameraViewInfo = this->memory.readMemory<FMinimalViewInfo>(
		this->cameraManager + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::SPlayerCameraManager::CameraInfo
	);
	return this->check(cameraViewInfo, "ViewInfo");
}

bool MecchaChameleon::resolveGameState() {
	this->gameState = this->memory.readMemory<uintptr_t>(this->world + Offsets::SWorld::GameState);
	return this->check(this->gameState, "GameState");
}

bool MecchaChameleon::validatePlayerArray() {
	TArray playerArray = memory.readMemory<TArray>(gameState + Offsets::SWorld::SGameState::PlayerArray);
	if (!this->check(playerArray, "PlayerArray")) return false;

	for (int i = 0; i < playerArray.count; i++) {
		uintptr_t playerState = this->memory.readMemory<uintptr_t>(playerArray.data + i * sizeof(uintptr_t));
		if (!this->check(playerState, "PlayerState")) continue;

		uintptr_t pawn = this->memory.readMemory<uintptr_t>(playerState + Offsets::SWorld::SGameState::SPlayerArray::Pawn);
		if (!this->check(pawn, "Pawn")) continue;

		const PlayerRole role = this->getRoleFromClass(pawn);
		if (role != PlayerRole::HUNTER && role != PlayerRole::SURVIVOR) continue;

		uintptr_t headPosition = this->memory.readMemory<uintptr_t>(pawn + Offsets::SWorld::SGameState::SPlayerArray::SPawn::HeadPosition);
		if (!this->check(headPosition, "HeadPosition")) continue;

		uintptr_t mesh = this->memory.readMemory<uintptr_t>(pawn + Offsets::SWorld::SGameState::SPlayerArray::SPawn::Mesh);
		if (!this->check(mesh, "Mesh")) continue;

		uintptr_t skeletalMesh = this->memory.readMemory<uintptr_t>(mesh + Offsets::SWorld::SGameState::SPlayerArray::SMesh::SkeletalMesh);
		if (!this->check(skeletalMesh, "SkeletalMesh")) continue;

		TArray componentSpace = this->readBoneTransforms(mesh);
		if (!this->check(componentSpace, "ComponentSpaceTransforms")) continue;
	}

	return true;
}

bool MecchaChameleon::resolveTeamArrayOffsets() {
	const uintptr_t gameStateClass = this->memory.readMemory<uintptr_t>(this->gameState + 0x10);
	if (!isValidPtr(gameStateClass)) return false;

	if (gameStateClass == this->teamOffsetsClass)
		return this->liveSurvivorsPlayerStateOffset != 0
			&& this->huntersPlayerStateOffset != 0;

	this->teamOffsetsClass = gameStateClass;
	this->liveSurvivorsPlayerStateOffset = 0;
	this->huntersPlayerStateOffset = 0;

	std::unordered_set<uintptr_t> seenClasses;
	uintptr_t currentClass = gameStateClass;
	while (isValidPtr(currentClass) && seenClasses.insert(currentClass).second) {
		std::unordered_set<uintptr_t> seenFields;
		uintptr_t field = this->memory.readMemory<uintptr_t>(currentClass + 0x50);
		while (isValidPtr(field) && seenFields.insert(field).second) {
			const std::string fieldName = this->resolveName(
				this->memory.readMemory<uint32_t>(field + 0x20)
			);
			const int32_t fieldOffset = this->memory.readMemory<int32_t>(field + 0x44);
			if (fieldOffset >= 0x100 && fieldOffset < 0x4000) {
				if (fieldName == "LiveSurvivors_PlayerState")
					this->liveSurvivorsPlayerStateOffset = static_cast<uintptr_t>(fieldOffset);
				else if (fieldName == "HuntersPlayerState")
					this->huntersPlayerStateOffset = static_cast<uintptr_t>(fieldOffset);
			}
			field = this->memory.readMemory<uintptr_t>(field + 0x18);
		}
		currentClass = this->memory.readMemory<uintptr_t>(currentClass + 0x40);
	}

	return this->liveSurvivorsPlayerStateOffset != 0
		&& this->huntersPlayerStateOffset != 0;
}

FVector MecchaChameleon::readRelativeLocation(uintptr_t rootComponent) {
	if (!this->isValidPtr(rootComponent)) return {};

	return this->memory.readMemory<FVector>(rootComponent + Offsets::SWorld::SLevel::SActor::SComponent::RelativeLocation);
}

FVector MecchaChameleon::readWorldLocation(uintptr_t pawn) {
	if (!this->isValidPtr(pawn)) return {};

	uintptr_t root = this->memory.readMemory<uintptr_t>(pawn + Offsets::SWorld::SLevel::SActor::RootComponent);

	if (!this->isValidPtr(root)) return {};

	return this->memory.readMemory<FVector>(root + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::SPawn::SRootComponent::ComponentToWorldTranslation);
}

bool MecchaChameleon::tryReadMoverSyncLocation(uintptr_t pawn, const FVector& groundTruth, FVector& outSync) {
	constexpr double kTol = 0.75;

	if (!this->isValidPtr(pawn)) return false;

	uintptr_t mover = this->memory.readMemory<uintptr_t>(pawn + Offsets::SWorld::SLevel::SActor::ExtendedPhysicsCharacterMoverComponent);
	if (!this->isValidPtr(mover)) return false;

	uintptr_t heapBase = this->memory.readMemory<uintptr_t>(mover + Offsets::SWorld::SLevel::SActor::SMoverComponent::SyncHeapPointer);
	if (!this->isValidPtr(heapBase)) return false;

	std::vector<uint8_t> heap(Offsets::SWorld::SLevel::SActor::SMoverComponent::SSyncHeap::ScanWindowSize);
	if (!this->memory.readRawMemory(heapBase, heap.data(), heap.size())) return false;

	uintptr_t matchAddress = 0;

	for (size_t off = 0; off + 0x20 <= heap.size(); off += 8) {
		double x{}, y{}, z{};
		std::memcpy(&x, heap.data() + off + Offsets::SWorld::SLevel::SActor::SMoverComponent::SSyncHeap::SDefaultSyncState::LocationX, sizeof(double));
		std::memcpy(&y, heap.data() + off + Offsets::SWorld::SLevel::SActor::SMoverComponent::SSyncHeap::SDefaultSyncState::LocationY, sizeof(double));
		std::memcpy(&z, heap.data() + off + Offsets::SWorld::SLevel::SActor::SMoverComponent::SSyncHeap::SDefaultSyncState::LocationZ, sizeof(double));

		if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) continue;
		if (std::abs(x) > 5'000'000.0 || std::abs(y) > 5'000'000.0 || std::abs(z) > 5'000'000.0) continue;
		if (abs(x - groundTruth.x) > kTol || abs(y - groundTruth.y) > kTol || abs(z - groundTruth.z) > kTol) continue;
		if (matchAddress != 0) return false;

		matchAddress = heapBase + off;
	}

	if (!matchAddress) return false;

	outSync.x = this->memory.readMemory<double>(matchAddress + Offsets::SWorld::SLevel::SActor::SMoverComponent::SSyncHeap::SDefaultSyncState::LocationX);
	outSync.y = this->memory.readMemory<double>(matchAddress + Offsets::SWorld::SLevel::SActor::SMoverComponent::SSyncHeap::SDefaultSyncState::LocationY);
	outSync.z = this->memory.readMemory<double>(matchAddress + Offsets::SWorld::SLevel::SActor::SMoverComponent::SSyncHeap::SDefaultSyncState::LocationZ);

	return true;
}

PlayerLocationRead MecchaChameleon::readPlayerLocation(uintptr_t pawn) {
	PlayerLocationRead result{};

	if (!isValidPtr(pawn)) return result;

	uintptr_t root = this->memory.readMemory<uintptr_t>(pawn + Offsets::SWorld::SLevel::SActor::RootComponent);
	if (!isValidPtr(root)) return result;

	result.relativeLocation = readRelativeLocation(root);
	result.worldLocation = readWorldLocation(pawn);

	result.hasWorldLocation = std::isfinite(result.worldLocation.x) && std::isfinite(result.worldLocation.y) && std::isfinite(result.worldLocation.z) && !(result.worldLocation.x == 0.0 && result.worldLocation.y == 0.0 && result.worldLocation.z == 0.0);
	if (result.hasWorldLocation) result.hasMoverSync = tryReadMoverSyncLocation(pawn, result.worldLocation, result.moverSyncLocation);
	
	return result;
}

FTransformD MecchaChameleon::readTransform(uintptr_t address)
{
	FTransformD transform{};

	if (!isValidPtr(address)) return transform;

	uint8_t bytes[Offsets::SWorld::SGameState::SPlayerArray::SMesh::BoneTransformStride]{};
	if (!this->memory.readRawMemory(address, bytes, sizeof(bytes))) return transform;

	std::memcpy(&transform.rotation, bytes + 0x00, sizeof(transform.rotation));
	std::memcpy(&transform.translation, bytes + 0x20, sizeof(transform.translation));
	std::memcpy(&transform.scale3d, bytes + 0x40, sizeof(transform.scale3d));

	return transform;
}

FVectorD MecchaChameleon::TransformPosition(const FTransformD& transform, const FVectorD& position)
{
	FVectorD scaled{
		position.x * transform.scale3d.x,
		position.y * transform.scale3d.y,
		position.z * transform.scale3d.z
	};

	FVectorD rotated = RotateVector(transform.rotation, scaled);

	return {
		rotated.x + transform.translation.x,
		rotated.y + transform.translation.y,
		rotated.z + transform.translation.z
	};
}

bool MecchaChameleon::isValidPtr(uintptr_t ptr) {
	constexpr uintptr_t minPtr = 0x10000ULL;
	constexpr uintptr_t maxPtr = 0x00007FFFFFFFFFFFULL;

	return ptr >= minPtr && ptr <= maxPtr;
}

bool MecchaChameleon::isValidTArray(const TArray& array, int32_t minCount, int32_t maxCount) {
	return isValidPtr(array.data)
		&& array.count >= minCount
		&& array.count <= maxCount
		&& array.max >= array.count
		&& array.max <= 4096;
}

TArray MecchaChameleon::readBoneTransforms(uintptr_t mesh) {
	TArray transforms = this->memory.readMemory<TArray>(mesh + Offsets::SWorld::SGameState::SPlayerArray::SMesh::ComponentSpaceTransforms);

	if (!isValidTArray(transforms, kSkeletonBoneCount, 256)) {
		transforms.data = this->memory.readMemory<uintptr_t>(mesh + Offsets::SWorld::SGameState::SPlayerArray::SMesh::CachedComponentSpaceTransforms);
		transforms.count = this->memory.readMemory<int32_t>(mesh + Offsets::SWorld::SGameState::SPlayerArray::SMesh::CachedComponentSpaceTransforms + 0x8);
		transforms.max = this->memory.readMemory<int32_t>(mesh + Offsets::SWorld::SGameState::SPlayerArray::SMesh::CachedComponentSpaceTransforms + 0xC);
	}

	return transforms;
}

std::vector<FVectorD> MecchaChameleon::readSkeletonBones(uintptr_t mesh) {
	std::vector<FVectorD> bones;

	if (!isValidPtr(mesh)) return bones;

	TArray transforms = this->readBoneTransforms(mesh);

	if (!isValidTArray(transforms, kSkeletonBoneCount, 256)) return bones;

	FTransformD componentToWorld = this->readTransform(mesh + Offsets::SWorld::SGameState::SPlayerArray::SMesh::ComponentToWorld);
	const int boneCount = min(transforms.count, kSkeletonBoneCount);
	const size_t stride = Offsets::SWorld::SGameState::SPlayerArray::SMesh::BoneTransformStride;
	std::vector<uint8_t> transformBytes(static_cast<size_t>(boneCount) * stride);

	if (!this->memory.readRawMemory(transforms.data, transformBytes.data(), transformBytes.size()))
		return bones;

	bones.reserve(boneCount);

	for (int boneIndex = 0; boneIndex < boneCount; boneIndex++) {
		const uint8_t* boneBytes = transformBytes.data() + static_cast<size_t>(boneIndex) * stride;
		FVectorD translation{};
		std::memcpy(&translation, boneBytes + 0x20, sizeof(translation));

		FVectorD worldBone = this->TransformPosition(componentToWorld, translation);
		if (!std::isfinite(worldBone.x) || !std::isfinite(worldBone.y) || !std::isfinite(worldBone.z))
			return {};
		bones.push_back(worldBone);
	}

	return bones;
}

bool MecchaChameleon::tryReadTrackedActor(
	uintptr_t playerState,
	uintptr_t localPawn,
	PlayerRole localRole,
	PlayerRole authoritativeRole,
	uintptr_t gameplayPawn,
	TrackedActor& outActor
) {
	if (!isValidPtr(playerState)) return false;

	std::string playerName = this->memory.readFString(playerState + Offsets::SWorld::SGameState::SPlayerArray::PlayerName);

	uintptr_t pawn = this->memory.readMemory<uintptr_t>(playerState + Offsets::SWorld::SGameState::SPlayerArray::Pawn);
	if (isValidPtr(gameplayPawn))
		pawn = gameplayPawn;
	if (!isValidPtr(pawn)) return false;

	PlayerRole playerRole = authoritativeRole;
	if (playerRole != PlayerRole::HUNTER && playerRole != PlayerRole::SURVIVOR)
		playerRole = this->getRoleFromClass(pawn);
	if (playerRole != PlayerRole::HUNTER && playerRole != PlayerRole::SURVIVOR)
		return false;

	uintptr_t headPosition = this->memory.readMemory<uintptr_t>(pawn + Offsets::SWorld::SGameState::SPlayerArray::SPawn::HeadPosition);
	double headRadius = 30.0;
	double playerSize = 90.0;

	// Head data is optional across pawn variants. Invalid optional data should
	// degrade the hat/static box, not remove the whole player from ESP.
	if (isValidPtr(headPosition)) {
		const double readHeadRadius = this->memory.readMemory<double>(headPosition + Offsets::SWorld::SGameState::SPlayerArray::SPawn::SHeadPosition::HeadRadius);
		const double readPlayerSize = this->memory.readMemory<double>(headPosition + Offsets::SWorld::SGameState::SPlayerArray::SPawn::SHeadPosition::PlayerSize);

		if (std::isfinite(readHeadRadius) && readHeadRadius >= 1.0 && readHeadRadius <= 250.0)
			headRadius = readHeadRadius;
		if (std::isfinite(readPlayerSize) && readPlayerSize >= 20.0 && readPlayerSize <= 500.0)
			playerSize = readPlayerSize;
	}

	uintptr_t mesh = this->memory.readMemory<uintptr_t>(pawn + Offsets::SWorld::SGameState::SPlayerArray::SPawn::Mesh);
	std::vector<FVectorD> bones = this->readSkeletonBones(mesh);

	PlayerLocationRead location = this->readPlayerLocation(pawn);
	if (!location.hasWorldLocation && bones.size() >= kSkeletonBoneCount) {
		const FVectorD& anchor = bones[SPINE1];
		if (std::isfinite(anchor.x) && std::isfinite(anchor.y) && std::isfinite(anchor.z)) {
			location.worldLocation = { anchor.x, anchor.y, anchor.z };
			location.hasWorldLocation = true;
		}
	}
	if (!location.hasWorldLocation) return false;

	const bool teamKnown = localRole != PlayerRole::UNKNOWN
		&& localRole != PlayerRole::SPECTATOR
		&& playerRole != PlayerRole::UNKNOWN
		&& playerRole != localRole;

	outActor = {
		location.worldLocation,
		bones,
		headRadius,
		playerSize,
		playerName,
		playerRole,
		false,
		teamKnown,
		pawn == localPawn,
		pawn,
		playerState
	};

	return true;
}

bool MecchaChameleon::resolveChain() {
	if (!resolvePersistentLevel()) return false;
	if (!resolveGameInstance()) return false;
	if (!resolveLocalPlayer()) return false;
	if (!resolvePlayerController()) return false;
	if (!resolveCameraManager()) return false;
	if (!resolveGameState()) return false;
	return true;
}

void MecchaChameleon::clearSnapshot() {
	std::lock_guard<std::mutex> lock(this->dataMutex);
	this->actors.clear();
	this->viewInfo = {};
	this->actorSmoothing.clear();
	this->actorCache.clear();
}

namespace {
	double distanceSquared(const FVector& a, const FVector& b) {
		const double dx = a.x - b.x;
		const double dy = a.y - b.y;
		const double dz = a.z - b.z;
		return dx * dx + dy * dy + dz * dz;
	}

	double distanceSquared(const FVectorD& a, const FVectorD& b) {
		const double dx = a.x - b.x;
		const double dy = a.y - b.y;
		const double dz = a.z - b.z;
		return dx * dx + dy * dy + dz * dz;
	}

	FVector lerpVector(const FVector& from, const FVector& to, double alpha) {
		return {
			from.x + (to.x - from.x) * alpha,
			from.y + (to.y - from.y) * alpha,
			from.z + (to.z - from.z) * alpha
		};
	}

	FVectorD lerpVector(const FVectorD& from, const FVectorD& to, double alpha) {
		return {
			from.x + (to.x - from.x) * alpha,
			from.y + (to.y - from.y) * alpha,
			from.z + (to.z - from.z) * alpha
		};
	}
}

void MecchaChameleon::stabilizeTrackedActor(TrackedActor& actor, std::chrono::steady_clock::time_point now) {
	constexpr double kRootOutlierDistanceSq = 2500.0 * 2500.0;
	constexpr double kPendingMatchDistanceSq = 250.0 * 250.0;
	constexpr double kBoneOutlierDistanceSq = 750.0 * 750.0;
	constexpr double kMaxBoneFromRootSq = 2000.0 * 2000.0;
	constexpr double kSmoothingSeconds = 0.045;

	auto [it, inserted] = this->actorSmoothing.try_emplace(actor.pawn);
	ActorSmoothingState& state = it->second;
	if (inserted) {
		state.location = actor.location;
		state.bones = actor.boneList;
		state.lastUpdate = now;
		state.lastGoodBones = now;
		return;
	}

	const double elapsed = std::clamp(
		std::chrono::duration<double>(now - state.lastUpdate).count(),
		0.001,
		0.1
	);
	const double alpha = 1.0 - std::exp(-elapsed / kSmoothingSeconds);
	bool acceptedTeleport = false;

	if (distanceSquared(state.location, actor.location) > kRootOutlierDistanceSq) {
		if (state.pendingLocationSamples > 0
			&& distanceSquared(state.pendingLocation, actor.location) <= kPendingMatchDistanceSq) {
			state.pendingLocationSamples++;
		}
		else {
			state.pendingLocation = actor.location;
			state.pendingLocationSamples = 1;
		}

		if (state.pendingLocationSamples >= 2) {
			state.location = actor.location;
			state.pendingLocationSamples = 0;
			acceptedTeleport = true;
		}
		else {
			actor.location = state.location;
			actor.boneList = state.bones;
			state.lastUpdate = now;
			return;
		}
	}
	else {
		state.pendingLocationSamples = 0;
		state.location = lerpVector(state.location, actor.location, alpha);
		actor.location = state.location;
	}

	bool bonesArePlausible = actor.boneList.size() == kSkeletonBoneCount;
	if (bonesArePlausible) {
		for (const FVectorD& bone : actor.boneList) {
			const double dx = bone.x - actor.location.x;
			const double dy = bone.y - actor.location.y;
			const double dz = bone.z - actor.location.z;
			if (dx * dx + dy * dy + dz * dz > kMaxBoneFromRootSq) {
				bonesArePlausible = false;
				break;
			}
		}
	}

	if (bonesArePlausible) {
		if (!acceptedTeleport && state.bones.size() == actor.boneList.size()) {
			for (size_t i = 0; i < actor.boneList.size(); i++) {
				if (distanceSquared(state.bones[i], actor.boneList[i]) <= kBoneOutlierDistanceSq)
					actor.boneList[i] = lerpVector(state.bones[i], actor.boneList[i], alpha);
				else
					actor.boneList[i] = state.bones[i];
			}
		}

		state.bones = actor.boneList;
		state.lastGoodBones = now;
	}
	else if (!state.bones.empty()
		&& std::chrono::duration<double>(now - state.lastGoodBones).count() <= 0.15) {
		actor.boneList = state.bones;
	}
	else {
		actor.boneList.clear();
		state.bones.clear();
	}

	state.lastUpdate = now;
}

bool MecchaChameleon::updateWorldPointer() {
	if (!this->gWorldAddress) return false;

	uintptr_t currentWorld = this->memory.readMemory<uintptr_t>(this->gWorldAddress);
	if (!currentWorld) return false;

	if (currentWorld != this->world) {
		this->world = currentWorld;
		this->chainResolved = false;
		this->persistentLevel = 0;
		this->gameInstance = 0;
		this->localPlayer = 0;
		this->playerController = 0;
		this->cameraManager = 0;
		this->gameState = 0;
		clearSnapshot();
	}

	return true;
}

void MecchaChameleon::update() {
	if (!updateWorldPointer()) {
		this->chainResolved = false;
		clearSnapshot();
		return;
	}

	if (!this->chainResolved && !resolveChain()) {
		clearSnapshot();
		return;
	}

	this->chainResolved = true;

	if (!refresh()) this->chainResolved = resolveChain() && refresh();
}

// Testing. nothing serious yet
void MecchaChameleon::applyFlatChams(uintptr_t pawn) {
	if (!pawn) return;

	uintptr_t mesh = this->memory.readMemory<uintptr_t>(
		pawn + Offsets::SWorld::SGameState::SPlayerArray::SPawn::Mesh
	);

	if (!mesh) return;

	TArray overrideMaterials = this->memory.readMemory<TArray>(mesh + Offsets::SWorld::SGameState::SPlayerArray::SPawn::SMesh::OverrideMaterials);

	if (!overrideMaterials.data || overrideMaterials.count <= 0 || overrideMaterials.count > 8) return;

	uintptr_t slot = overrideMaterials.data;
	uintptr_t material = this->memory.readMemory<uintptr_t>(slot);

	if (!material) return;

	std::string materialName = this->getNameByPtr(material);

	if (materialName == "M_PaintTarget") return;

	uintptr_t parentMaterial = this->memory.readMemory<uintptr_t>(material + Offsets::SWorld::SGameState::SPlayerArray::SPawn::SMesh::SMaterial::ParentMaterial);

	if (!parentMaterial) return;

	std::string parentName = this->getNameByPtr(parentMaterial);

	if (parentName != "M_PaintTarget") return;

	this->memory.writeMemory<uintptr_t>(slot, parentMaterial);
}

bool MecchaChameleon::refresh() {
	if (!this->chainResolved) return false;
	if (!isValidPtr(this->gameState) || !isValidPtr(this->cameraManager) || !isValidPtr(this->playerController)) return false;

	uintptr_t localPawn = this->memory.readMemory<uintptr_t>(
		this->playerController + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::AcknowledgedPawn
	);
	if (!isValidPtr(localPawn)) {
		localPawn = this->memory.readMemory<uintptr_t>(
			this->playerController + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::LocalPawn
		);
	}

	this->isValidPtr(localPawn) ? this->localPlayerWorldLocation = readWorldLocation(localPawn) : this->localPlayerWorldLocation = {};

	PlayerRole localRole = this->getRoleFromClass(localPawn);

	FMinimalViewInfo newViewInfo = this->memory.readMemory<FMinimalViewInfo>(
		this->cameraManager + Offsets::SWorld::SGameInstance::SLocalPlayers::SPlayerController::SPlayerCameraManager::CameraInfo
	);

	bool localPawnIsLive = localRole == PlayerRole::HUNTER
		|| localRole == PlayerRole::SURVIVOR;

	TArray playerArray = this->memory.readMemory<TArray>(this->gameState + Offsets::SWorld::SGameState::PlayerArray);
	if (!isValidTArray(playerArray, 1, kMaxTrackedPlayers)) {
		std::lock_guard<std::mutex> lock(this->dataMutex);
		this->actors.clear();
		this->viewInfo = newViewInfo;
		return false;
	}

	std::vector<TrackedActor> newActors;
	newActors.reserve(playerArray.count);
	std::vector<uintptr_t> playerStates(static_cast<size_t>(playerArray.count));
	std::unordered_set<uintptr_t> seenPawns;
	std::unordered_set<uintptr_t> seenPlayerStates;
	const auto snapshotTime = std::chrono::steady_clock::now();

	if (!this->memory.readRawMemory(
		playerArray.data,
		playerStates.data(),
		playerStates.size() * sizeof(uintptr_t)
	)) return false;

	auto readPlayerStateSet = [&](uintptr_t offset, std::unordered_set<uintptr_t>& out) {
		const TArray array = this->memory.readMemory<TArray>(this->gameState + offset);
		if (array.count == 0) return array.max >= 0 && array.max <= kMaxTrackedPlayers;
		if (!isValidTArray(array, 1, kMaxTrackedPlayers)) return false;

		std::vector<uintptr_t> values(static_cast<size_t>(array.count));
		if (!this->memory.readRawMemory(array.data, values.data(), values.size() * sizeof(uintptr_t)))
			return false;

		const TArray verified = this->memory.readMemory<TArray>(this->gameState + offset);
		if (verified.data != array.data || verified.count != array.count || verified.max != array.max)
			return false;

		for (uintptr_t value : values) {
			if (isValidPtr(value)) out.insert(value);
		}
		return true;
	};

	std::unordered_set<uintptr_t> liveSurvivorStates;
	std::unordered_set<uintptr_t> hunterStates;
	const bool teamOffsetsResolved = this->resolveTeamArrayOffsets();
	const bool replicatedTeamsValid = teamOffsetsResolved
		&& readPlayerStateSet(this->liveSurvivorsPlayerStateOffset, liveSurvivorStates)
		&& readPlayerStateSet(this->huntersPlayerStateOffset, hunterStates);

	if (!replicatedTeamsValid) {
		std::lock_guard<std::mutex> lock(this->dataMutex);
		this->actors.clear();
		this->actorCache.clear();
		this->actorSmoothing.clear();
		this->viewInfo = newViewInfo;
		return true;
	}

	uintptr_t localPlayerState = 0;
	for (uintptr_t playerState : playerStates) {
		if (!isValidPtr(playerState)) continue;
		const uintptr_t candidatePawn = this->memory.readMemory<uintptr_t>(
			playerState + Offsets::SWorld::SGameState::SPlayerArray::Pawn
		);
		if (candidatePawn == localPawn) {
			localPlayerState = playerState;
			break;
		}
	}
	const bool localIsHunter = hunterStates.contains(localPlayerState)
		&& !liveSurvivorStates.contains(localPlayerState);
	const bool localIsSurvivor = liveSurvivorStates.contains(localPlayerState)
		&& !hunterStates.contains(localPlayerState);
	if (localIsHunter)
		localRole = PlayerRole::HUNTER;
	else if (localIsSurvivor)
		localRole = PlayerRole::SURVIVOR;
	localPawnIsLive = localIsHunter || localIsSurvivor;

	std::unordered_set<uintptr_t> playerStateLookup;
	for (uintptr_t playerState : playerStates) {
		if (isValidPtr(playerState))
			playerStateLookup.insert(playerState);
	}
	std::unordered_map<uintptr_t, uintptr_t> gameplayPawns;
	const TArray levelActors = this->memory.readMemory<TArray>(
		this->persistentLevel + Offsets::SWorld::SLevel::Actors
	);
	if (isValidTArray(levelActors, 1, 20000)) {
		std::vector<uintptr_t> levelActorValues(static_cast<size_t>(levelActors.count));
		if (this->memory.readRawMemory(
			levelActors.data,
			levelActorValues.data(),
			levelActorValues.size() * sizeof(uintptr_t)
		)) {
			for (uintptr_t candidate : levelActorValues) {
				if (!isValidPtr(candidate)) continue;
				const uintptr_t candidateState = this->memory.readMemory<uintptr_t>(
					candidate + Offsets::SWorld::SLevel::SActor::PlayerState
				);
				if (!playerStateLookup.contains(candidateState)) continue;

				const std::string candidateName = this->getNameByPtr(candidate);
				if (candidateName.find("FirstPersonCharacter") == std::string::npos)
					continue;

				const PlayerLocationRead candidateLocation = this->readPlayerLocation(candidate);
				if (!candidateLocation.hasWorldLocation) continue;
				gameplayPawns[candidateState] = candidate;
			}
		}
	}

	const TArray verifiedPlayerArray = this->memory.readMemory<TArray>(this->gameState + Offsets::SWorld::SGameState::PlayerArray);
	if (!isValidTArray(verifiedPlayerArray, 1, kMaxTrackedPlayers)
		|| verifiedPlayerArray.data != playerArray.data
		|| verifiedPlayerArray.count != playerArray.count
		|| verifiedPlayerArray.max != playerArray.max)
		return false;

	for (uintptr_t playerState : playerStates) {
		if (!isValidPtr(playerState)) continue;
		seenPlayerStates.insert(playerState);

		if (localIsHunter && !liveSurvivorStates.contains(playerState)) {
			this->actorCache.erase(playerState);
			continue;
		}

		TrackedActor actor{};
		PlayerRole authoritativeRole = PlayerRole::UNKNOWN;
		if (liveSurvivorStates.contains(playerState))
			authoritativeRole = PlayerRole::SURVIVOR;
		else if (hunterStates.contains(playerState))
			authoritativeRole = PlayerRole::HUNTER;
		const auto gameplayPawnIt = gameplayPawns.find(playerState);
		const uintptr_t gameplayPawn = gameplayPawnIt != gameplayPawns.end()
			? gameplayPawnIt->second
			: 0;

		if (!this->tryReadTrackedActor(playerState, localPawn, localRole, authoritativeRole, gameplayPawn, actor)) {
			if (!this->tryReadTrackedActor(playerState, localPawn, localRole, authoritativeRole, gameplayPawn, actor)) {
				auto cached = this->actorCache.find(playerState);
				if (cached != this->actorCache.end()) {
					const uintptr_t currentPawn = this->memory.readMemory<uintptr_t>(
						playerState + Offsets::SWorld::SGameState::SPlayerArray::Pawn
					);
					const PlayerRole currentRole = isValidPtr(currentPawn) ? getRoleFromClass(currentPawn) : PlayerRole::UNKNOWN;
					const bool explicitlyGone = currentRole == PlayerRole::UNKNOWN
						|| currentRole == PlayerRole::SPECTATOR
						|| (isValidPtr(currentPawn) && currentPawn != cached->second.actor.pawn);
					if (explicitlyGone) {
						this->actorCache.erase(cached);
					}
					else if (std::chrono::duration<double>(snapshotTime - cached->second.lastSuccessfulRead).count() <= 2.0) {
						seenPawns.insert(cached->second.actor.pawn);
						newActors.push_back(cached->second.actor);
					}
				}
				continue;
			}
		}
		actor.isLocalPlayer = playerState == localPlayerState;

		if (!localPawnIsLive
			&& actor.role != PlayerRole::HUNTER
			&& actor.role != PlayerRole::SURVIVOR) {
			this->actorCache.erase(playerState);
			continue;
		}

		if (replicatedTeamsValid && (localIsHunter || localIsSurvivor)) {
			const bool actorIsSurvivor = liveSurvivorStates.contains(playerState);
			actor.teamKnown = true;
			actor.sameTeam = localIsHunter ? !actorIsSurvivor : actorIsSurvivor;
		}

		this->stabilizeTrackedActor(actor, snapshotTime);
		seenPawns.insert(actor.pawn);
		this->actorCache[playerState] = { actor, snapshotTime };
		newActors.push_back(std::move(actor));
	}

	for (auto it = this->actorCache.begin(); it != this->actorCache.end();) {
		if (seenPlayerStates.contains(it->first)) {
			++it;
			continue;
		}

		const uintptr_t currentPawn = this->memory.readMemory<uintptr_t>(
			it->first + Offsets::SWorld::SGameState::SPlayerArray::Pawn
		);
		const PlayerRole currentRole = isValidPtr(currentPawn) ? getRoleFromClass(currentPawn) : PlayerRole::UNKNOWN;
		const bool expired = std::chrono::duration<double>(snapshotTime - it->second.lastSuccessfulRead).count() > 2.0;
		const bool explicitlyGone = currentRole == PlayerRole::UNKNOWN
			|| currentRole == PlayerRole::SPECTATOR
			|| (isValidPtr(currentPawn) && currentPawn != it->second.actor.pawn);
		if (expired || explicitlyGone) {
			it = this->actorCache.erase(it);
			continue;
		}

		if (!seenPawns.contains(it->second.actor.pawn)) {
			seenPawns.insert(it->second.actor.pawn);
			newActors.push_back(it->second.actor);
		}
		++it;
	}

	for (auto it = this->actorSmoothing.begin(); it != this->actorSmoothing.end();) {
		if (!seenPawns.contains(it->first))
			it = this->actorSmoothing.erase(it);
		else
			++it;
	}

	std::lock_guard<std::mutex> lock(this->dataMutex);
	this->actors = std::move(newActors);
	this->viewInfo = newViewInfo;

	return true;
}
