/*
 * Copyright (c) 2026 Project CHIP Authors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "NcpThreadBorderRouter.h"

#include <algorithm>

#include <app/clusters/thread-network-diagnostics-server/ThreadNetworkDiagnosticsCluster.h>
#include <data-model-providers/codegen/ClusterIntegration.h>
#include <lib/core/CHIPEncoding.h>
#include <lib/support/CodeUtils.h>
#include <platform/ESP32/ESP32Utils.h>

#include <openthread/platform/radio.h>

using namespace chip;
using namespace chip::app;
using chip::app::Clusters::ThreadNetworkDiagnosticsCluster;
namespace ThreadNetworkDiagnostics = chip::app::Clusters::ThreadNetworkDiagnostics;
using namespace chip::app::Clusters::ThreadNetworkDiagnostics;
using namespace chip::app::Clusters::ThreadNetworkDiagnostics::Attributes;
using DeviceLayer::Internal::ESP32Utils;

extern NcpThreadBorderRouter gNcpThreadBorderRouter;

namespace {

RoutingRoleEnum ToRoutingRole(otDeviceRole role, bool routerEligible)
{
    switch (role)
    {
    case OT_DEVICE_ROLE_DISABLED:
        return RoutingRoleEnum::kUnspecified;
    case OT_DEVICE_ROLE_DETACHED:
        return RoutingRoleEnum::kUnassigned;
    case OT_DEVICE_ROLE_CHILD:
        return routerEligible ? RoutingRoleEnum::kReed : RoutingRoleEnum::kEndDevice;
    case OT_DEVICE_ROLE_ROUTER:
        return RoutingRoleEnum::kRouter;
    case OT_DEVICE_ROLE_LEADER:
        return RoutingRoleEnum::kLeader;
    }
    return RoutingRoleEnum::kUnspecified;
}

DataModel::Nullable<int8_t> EncodeRssi(int8_t rssi)
{
    return rssi == OT_RADIO_RSSI_INVALID ? DataModel::Nullable<int8_t>() : DataModel::MakeNullable(std::min(int8_t{ 0 }, rssi));
}

CHIP_ERROR EncodeNeighbors(AttributeValueEncoder & encoder, Span<const otNeighborInfo> neighbors)
{
    return encoder.EncodeList([&](const auto & list) -> CHIP_ERROR {
        for (const auto & entry : neighbors)
        {
            ThreadNetworkDiagnostics::Structs::NeighborTableStruct::Type value;
            value.extAddress       = Encoding::BigEndian::Get64(entry.mExtAddress.m8);
            value.age              = entry.mAge;
            value.rloc16           = entry.mRloc16;
            value.linkFrameCounter = entry.mLinkFrameCounter;
            value.mleFrameCounter  = entry.mMleFrameCounter;
            value.lqi              = entry.mLinkQualityIn;
            value.averageRssi      = EncodeRssi(entry.mAverageRssi);
            value.lastRssi         = EncodeRssi(entry.mLastRssi);
            value.frameErrorRate   = static_cast<uint8_t>((uint32_t(entry.mFrameErrorRate) * 100) / UINT16_MAX);
            value.messageErrorRate = static_cast<uint8_t>((uint32_t(entry.mMessageErrorRate) * 100) / UINT16_MAX);
            value.rxOnWhenIdle     = entry.mRxOnWhenIdle;
            value.fullThreadDevice = entry.mFullThreadDevice;
            value.fullNetworkData  = entry.mFullNetworkData;
            value.isChild          = entry.mIsChild;
            ReturnErrorOnFailure(list.Encode(value));
        }
        return CHIP_NO_ERROR;
    });
}

CHIP_ERROR EncodeRoutes(AttributeValueEncoder & encoder, Span<const otRouterInfo> routers)
{
    return encoder.EncodeList([&](const auto & list) -> CHIP_ERROR {
        for (const auto & entry : routers)
        {
            ThreadNetworkDiagnostics::Structs::RouteTableStruct::Type value;
            value.extAddress      = Encoding::BigEndian::Get64(entry.mExtAddress.m8);
            value.rloc16          = entry.mRloc16;
            value.routerId        = entry.mRouterId;
            value.nextHop         = entry.mNextHop;
            value.pathCost        = entry.mPathCost;
            value.LQIIn           = entry.mLinkQualityIn;
            value.LQIOut          = entry.mLinkQualityOut;
            value.age             = entry.mAge;
            value.allocated       = entry.mAllocated;
            value.linkEstablished = entry.mLinkEstablished;
            ReturnErrorOnFailure(list.Encode(value));
        }
        return CHIP_NO_ERROR;
    });
}

CodegenRegisteredServerCluster<ThreadNetworkDiagnosticsCluster> & DiagnosticsCluster(EndpointId endpoint)
{
    static CodegenRegisteredServerCluster<ThreadNetworkDiagnosticsCluster> cluster(
        endpoint, ThreadNetworkDiagnosticsCluster::ClusterType::kMinimal, gNcpThreadBorderRouter);
    return cluster;
}

} // namespace

CHIP_ERROR NcpThreadBorderRouter::ReadAttribute(AttributeId attribute, AttributeValueEncoder & encoder)
{
    if (attribute == ActiveNetworkFaultsList::Id)
    {
        return encoder.EncodeEmptyList();
    }
    ReturnErrorOnFailure(ESP32Utils::MapError(mVisible.stateError));
    const otDeviceRole role = mVisible.state.role;
    if (attribute == RoutingRole::Id)
    {
        if (role == OT_DEVICE_ROLE_CHILD)
        {
            ReturnErrorOnFailure(ESP32Utils::MapError(mVisible.diagnosticsError));
        }
        return encoder.Encode(ToRoutingRole(role, mVisible.diagnostics.router_eligible));
    }
    if (role == OT_DEVICE_ROLE_DISABLED || role == OT_DEVICE_ROLE_DETACHED)
    {
        return (attribute == NeighborTable::Id || attribute == RouteTable::Id) ? encoder.EncodeEmptyList() : encoder.EncodeNull();
    }

    switch (attribute)
    {
    case NeighborTable::Id:
        ReturnErrorOnFailure(ESP32Utils::MapError(mVisible.neighborsError));
        return EncodeNeighbors(encoder, { mVisible.neighbors.data(), mVisible.neighborsCount });
    case RouteTable::Id:
        ReturnErrorOnFailure(ESP32Utils::MapError(mVisible.routersError));
        return EncodeRoutes(encoder, { mVisible.routers.data(), mVisible.routersCount });
    case NetworkName::Id:
    case ExtendedPanId::Id:
    case MeshLocalPrefix::Id:
    case SecurityPolicy::Id:
    case ChannelPage0Mask::Id:
    case OperationalDatasetComponents::Id:
        return ReadDatasetAttribute(attribute, encoder);
    default:
        break;
    }

    ReturnErrorOnFailure(ESP32Utils::MapError(mVisible.diagnosticsError));
    const auto & diagnostics = mVisible.diagnostics;
    switch (attribute)
    {
    case Channel::Id:
        return encoder.Encode(static_cast<uint16_t>(diagnostics.channel));
    case PanId::Id:
        return encoder.Encode(diagnostics.pan_id);
    case PartitionId::Id:
        return encoder.Encode(diagnostics.leader.mPartitionId);
    case Weighting::Id:
        return encoder.Encode(static_cast<uint16_t>(diagnostics.leader.mWeighting));
    case DataVersion::Id:
        return encoder.Encode(static_cast<uint16_t>(diagnostics.leader.mDataVersion));
    case StableDataVersion::Id:
        return encoder.Encode(static_cast<uint16_t>(diagnostics.leader.mStableDataVersion));
    case LeaderRouterId::Id:
        return encoder.Encode(diagnostics.leader.mLeaderRouterId);
    case ExtAddress::Id:
        return encoder.Encode(Encoding::BigEndian::Get64(diagnostics.extended_address.m8));
    case Rloc16::Id:
        return encoder.Encode(diagnostics.rloc16);
    default:
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }
}

CHIP_ERROR NcpThreadBorderRouter::ReadDatasetAttribute(AttributeId attribute, AttributeValueEncoder & encoder)
{
    if (mVisible.active.error == ESP_ERR_NOT_FOUND)
    {
        return encoder.EncodeNull();
    }
    ReturnErrorOnFailure(ESP32Utils::MapError(mVisible.active.error));
    Thread::OperationalDatasetView dataset;
    ReturnErrorOnFailure(dataset.Init({ mVisible.active.tlvs.mTlvs, mVisible.active.tlvs.mLength }));
    switch (attribute)
    {
    case NetworkName::Id: {
        char name[OT_NETWORK_NAME_MAX_SIZE + 1];
        return dataset.GetNetworkName(name) == CHIP_NO_ERROR ? encoder.Encode(CharSpan::fromCharString(name))
                                                             : encoder.EncodeNull();
    }
    case ExtendedPanId::Id: {
        uint64_t id;
        return dataset.GetExtendedPanId(id) == CHIP_NO_ERROR ? encoder.Encode(id) : encoder.EncodeNull();
    }
    case MeshLocalPrefix::Id: {
        uint8_t prefix[OT_MESH_LOCAL_PREFIX_SIZE];
        if (dataset.GetMeshLocalPrefix(prefix) != CHIP_NO_ERROR)
        {
            return encoder.EncodeNull();
        }
        uint8_t encoded[sizeof(prefix) + 1] = { sizeof(prefix) * 8 };
        std::copy(std::begin(prefix), std::end(prefix), encoded + 1);
        return encoder.Encode(ByteSpan(encoded));
    }
    case SecurityPolicy::Id: {
        uint32_t policy;
        if (dataset.GetSecurityPolicy(policy) != CHIP_NO_ERROR)
        {
            return encoder.EncodeNull();
        }
        ThreadNetworkDiagnostics::Structs::SecurityPolicy::Type value;
        value.rotationTime = static_cast<uint16_t>(policy >> 16);
        value.flags        = static_cast<uint16_t>(policy);
        return encoder.Encode(value);
    }
    case ChannelPage0Mask::Id: {
        ByteSpan masks;
        if (dataset.GetChannelMask(masks) == CHIP_NO_ERROR)
        {
            while (masks.size() >= 2 && masks[1] <= masks.size() - 2)
            {
                if (masks[0] == 0 && masks[1] == 4)
                {
                    return encoder.Encode(masks.SubSpan(2, 4));
                }
                masks = masks.SubSpan(2 + masks[1]);
            }
        }
        return encoder.EncodeNull();
    }
    case OperationalDatasetComponents::Id: {
        uint64_t timestamp;
        uint32_t policyOrDelay;
        uint16_t channelOrPanId;
        uint8_t key[OT_NETWORK_KEY_SIZE];
        uint8_t pskc[OT_PSKC_MAX_SIZE];
        uint8_t prefix[OT_MESH_LOCAL_PREFIX_SIZE];
        char name[OT_NETWORK_NAME_MAX_SIZE + 1];
        ByteSpan bytes;
        ThreadNetworkDiagnostics::Structs::OperationalDatasetComponents::Type value;
        value.activeTimestampPresent  = dataset.GetActiveTimestamp(timestamp) == CHIP_NO_ERROR;
        value.pendingTimestampPresent = dataset.GetPendingTimestamp(timestamp) == CHIP_NO_ERROR;
        value.masterKeyPresent        = dataset.GetMasterKey(key) == CHIP_NO_ERROR;
        value.networkNamePresent      = dataset.GetNetworkName(name) == CHIP_NO_ERROR;
        value.extendedPanIdPresent    = dataset.GetExtendedPanIdAsByteSpan(bytes) == CHIP_NO_ERROR;
        value.meshLocalPrefixPresent  = dataset.GetMeshLocalPrefix(prefix) == CHIP_NO_ERROR;
        value.delayPresent            = dataset.GetDelayTimer(policyOrDelay) == CHIP_NO_ERROR;
        value.panIdPresent            = dataset.GetPanId(channelOrPanId) == CHIP_NO_ERROR;
        value.channelPresent          = dataset.GetChannel(channelOrPanId) == CHIP_NO_ERROR;
        value.pskcPresent             = dataset.GetPSKc(pskc) == CHIP_NO_ERROR;
        value.securityPolicyPresent   = dataset.GetSecurityPolicy(policyOrDelay) == CHIP_NO_ERROR;
        value.channelMaskPresent      = dataset.GetChannelMask(bytes) == CHIP_NO_ERROR;
        return encoder.Encode(value);
    }
    default:
        return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
    }
}

void MatterThreadNetworkDiagnosticsClusterInitCallback(EndpointId endpoint)
{
    VerifyOrDie(DiagnosticsCluster(endpoint).Register() == CHIP_NO_ERROR);
}

void MatterThreadNetworkDiagnosticsClusterShutdownCallback(EndpointId endpoint, MatterClusterShutdownType)
{
    DiagnosticsCluster(endpoint).Unregister();
}

void MatterThreadNetworkDiagnosticsPluginServerInitCallback() {}

void MatterThreadNetworkDiagnosticsPluginServerShutdownCallback() {}
