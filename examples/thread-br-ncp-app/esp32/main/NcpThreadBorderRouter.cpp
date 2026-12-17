/*
 * Copyright (c) 2026 Project CHIP Authors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "NcpThreadBorderRouter.h"

#include <cstring>

#include <app/clusters/thread-network-diagnostics-server/ThreadNetworkDiagnosticsCluster.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/logging/CHIPLogging.h>
#include <platform/DiagnosticDataProvider.h>
#include <platform/ESP32/ESP32Utils.h>
#include <platform/PlatformManager.h>

#include <esp_openthread_ncp_br.h>
#include <esp_openthread_ncp_cli.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/task.h>

using namespace chip;
using namespace chip::DeviceLayer;
using namespace chip::app::Clusters;

namespace {
constexpr char kBorderRouterName[] = "Espressif-ThreadBR-NCP";
constexpr int64_t kAttachTimeoutUs = 60 * 1000 * 1000;

bool IsAttached(otDeviceRole role)
{
    return role == OT_DEVICE_ROLE_CHILD || role == OT_DEVICE_ROLE_ROUTER || role == OT_DEVICE_ROLE_LEADER;
}

esp_err_t JoinThreadNetwork(const otOperationalDatasetTlvs & dataset)
{
    esp_err_t error = esp_openthread_ncp_host_join(dataset.mTlvs, dataset.mLength);
    if (error != ESP_OK)
    {
        return error;
    }

    // After rollback, waiting for the old role to recover can exceed the controller's response timeout.
    esp_openthread_ncp_state_t state;
    if (esp_openthread_ncp_host_read_state(&state) == ESP_OK && state.role == OT_DEVICE_ROLE_DETACHED)
    {
        char command[]  = "ot";
        char property[] = "state";
        char role[]     = "detached";
        char * argv[]   = { command, property, role };
        error           = esp_openthread_ncp_cli_execute(3, argv, false);
        if (error != ESP_OK)
        {
            ChipLogError(AppServer, "Cannot start fresh Thread attach: %s", esp_err_to_name(error));
        }
    }
    return ESP_OK;
}
} // namespace

esp_err_t NcpThreadBorderRouter::Start(esp_netif_t * wifi)
{
    VerifyOrReturnError(wifi != nullptr, ESP_ERR_INVALID_ARG);
    mWifi           = wifi;
    esp_err_t error = esp_openthread_ncp_host_read_identity(&mIdentity);
    if (error != ESP_OK)
    {
        return error;
    }
    ReadState();
    ReadDiagnostics();
    mVisible           = mPoll;
    mQueue             = xQueueCreateStatic(1, sizeof(Request), mQueueStorage, &mQueueControl);
    BaseType_t created = xTaskCreate([](void * context) { static_cast<NcpThreadBorderRouter *>(context)->Worker(); }, "MatterNcp",
                                     6144, this, 4, nullptr);
    return created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void NcpThreadBorderRouter::Restore(bool commissioned)
{
    if (!mRequestPending)
    {
        if (!commissioned)
        {
            Submit(Operation::kClear, {});
        }
        else if (mVisible.active.error != ESP_ERR_NOT_FOUND)
        {
            Submit(Operation::kResume, {});
        }
    }
}

void NcpThreadBorderRouter::OnStartup(Listener & listener)
{
    mListener = &listener;
    listener.OnBorderRouterNameChanged(CharSpan::fromCharString(kBorderRouterName));
    listener.OnBorderAgentIdChanged(BorderAgentId(mIdentity.border_agent_id));
    listener.OnInterfaceEnabledChanged(mVisible.state.interface_up);
}

void NcpThreadBorderRouter::OnShutdown(Listener & listener)
{
    if (mListener == &listener)
    {
        mListener = nullptr;
        mCompletion.Clear();
    }
}

CHIP_ERROR NcpThreadBorderRouter::GetDataset(Thread::OperationalDataset & dataset, DatasetType type)
{
    const Dataset & cached = type == DatasetType::kActive ? mVisible.active : mVisible.pending;
    VerifyOrReturnError(cached.error != ESP_ERR_NOT_FOUND, CHIP_ERROR_NOT_FOUND);
    ReturnErrorOnFailure(Internal::ESP32Utils::MapError(cached.error));
    return dataset.Init(ByteSpan(cached.tlvs.mTlvs, cached.tlvs.mLength));
}

CHIP_ERROR NcpThreadBorderRouter::SetActiveDataset(Thread::OperationalDatasetView dataset, CompletionCallback::Owned onComplete)
{
    VerifyOrReturnError(!mRequestPending, CHIP_ERROR_BUSY);
    VerifyOrReturnError(mVisible.active.error == ESP_ERR_NOT_FOUND, CHIP_ERROR_INCORRECT_STATE);
    VerifyOrReturnError(dataset.IsComplete(), CHIP_ERROR_INVALID_ARGUMENT);
    mCompletion.Enqueue(std::move(onComplete));
    Submit(Operation::kActivate, dataset.AsByteSpan());
    return CHIP_NO_ERROR;
}

CHIP_ERROR NcpThreadBorderRouter::SetPendingDataset(Thread::OperationalDatasetView dataset, CompletionCallback::Owned onComplete)
{
    VerifyOrReturnError(!mRequestPending, CHIP_ERROR_BUSY);
    VerifyOrReturnError(mVisible.stateError == ESP_OK && IsAttached(mVisible.state.role), CHIP_ERROR_INCORRECT_STATE);
    mCompletion.Enqueue(std::move(onComplete));
    Submit(Operation::kPending, dataset.AsByteSpan());
    return CHIP_NO_ERROR;
}

CHIP_ERROR NcpThreadBorderRouter::ClearActiveDataset(CompletionCallback::Owned onComplete)
{
    mCompletion.Clear();
    mCompletion.Enqueue(std::move(onComplete));
    Submit(Operation::kClear, {});
    return CHIP_NO_ERROR;
}

void NcpThreadBorderRouter::Submit(Operation operation, ByteSpan dataset)
{
    Request request{ operation, ++mRequestId, {} };
    VerifyOrDie(dataset.size() <= sizeof(request.dataset.mTlvs));
    if (!dataset.empty())
    {
        std::memcpy(request.dataset.mTlvs, dataset.data(), dataset.size());
        request.dataset.mLength = static_cast<uint8_t>(dataset.size());
    }
    mRequestPending = true;
    VerifyOrDie(xQueueOverwrite(mQueue, &request) == pdPASS);
}

esp_err_t NcpThreadBorderRouter::Execute(const Request & request)
{
    switch (request.operation)
    {
    case Operation::kActivate:
        return JoinThreadNetwork(request.dataset);
    case Operation::kPending:
        return esp_openthread_ncp_host_set_pending_dataset(&request.dataset);
    case Operation::kResume: {
        otOperationalDatasetTlvs dataset{};
        esp_err_t error = esp_openthread_ncp_host_read_dataset(false, &dataset);
        return error == ESP_OK ? esp_openthread_ncp_host_resume() : error;
    }
    case Operation::kClear:
        return esp_openthread_ncp_host_clear_datasets();
    }
    return ESP_ERR_INVALID_ARG;
}

void NcpThreadBorderRouter::Worker()
{
    uint32_t attaching       = 0;
    int64_t attachDeadline   = 0;
    bool borderRouterStarted = false;
    while (true)
    {
        Request request;
        uint32_t completed = 0;
        CHIP_ERROR error   = CHIP_NO_ERROR;
        if (xQueueReceive(mQueue, &request, pdMS_TO_TICKS(1000)) == pdTRUE)
        {
            attaching        = 0;
            esp_err_t result = Execute(request);
            if (request.operation == Operation::kClear && result != ESP_OK)
            {
                // Reboot before the cluster removes its rollback marker.
                ChipLogError(AppServer, "Cannot clear NCP datasets: %s", esp_err_to_name(result));
                esp_restart();
            }
            if (request.operation == Operation::kActivate && result == ESP_OK)
            {
                attaching      = request.id;
                attachDeadline = esp_timer_get_time() + kAttachTimeoutUs;
            }
            else
            {
                completed = request.id;
                error     = Internal::ESP32Utils::MapError(result);
            }
        }
        esp_ip6_addr_t linkLocal;
        if (!borderRouterStarted && esp_netif_get_ip6_linklocal(mWifi, &linkLocal) == ESP_OK)
        {
            ESP_ERROR_CHECK(esp_openthread_ncp_br_start(mWifi));
            borderRouterStarted = true;
        }
        ReadState();
        if (attaching != 0)
        {
            const bool attached = mPoll.stateError == ESP_OK && mPoll.state.interface_up && mPoll.active.error == ESP_OK &&
                IsAttached(mPoll.state.role);
            if (attached || esp_timer_get_time() >= attachDeadline)
            {
                completed = attaching;
                attaching = 0;
                error     = attached ? CHIP_NO_ERROR : CHIP_ERROR_TIMEOUT;
            }
        }
        if (completed != 0)
        {
            Publish(completed, error);
        }
        ReadDiagnostics();
        Publish(0, CHIP_NO_ERROR);
    }
}

void NcpThreadBorderRouter::ReadState()
{
    mPoll.stateError    = esp_openthread_ncp_host_read_state(&mPoll.state);
    mPoll.active.error  = esp_openthread_ncp_host_read_dataset(false, &mPoll.active.tlvs);
    mPoll.pending.error = esp_openthread_ncp_host_read_dataset(true, &mPoll.pending.tlvs);
}

void NcpThreadBorderRouter::ReadDiagnostics()
{
    if (mPoll.stateError == ESP_OK && IsAttached(mPoll.state.role))
    {
        mPoll.diagnosticsError = esp_openthread_ncp_host_read_diagnostics(&mPoll.diagnostics);
        mPoll.neighborsCount   = mPoll.neighbors.size();
        mPoll.neighborsError   = esp_openthread_ncp_host_read_neighbors(mPoll.neighbors.data(), &mPoll.neighborsCount);
        mPoll.routersCount     = mPoll.routers.size();
        mPoll.routersError     = esp_openthread_ncp_host_read_routers(mPoll.routers.data(), &mPoll.routersCount);
    }
}

bool NcpThreadBorderRouter::Dataset::Changed(const Dataset & other) const
{
    return error != other.error ||
        (error == ESP_OK && (tlvs.mLength != other.tlvs.mLength || std::memcmp(tlvs.mTlvs, other.tlvs.mTlvs, tlvs.mLength) != 0));
}

void NcpThreadBorderRouter::Publish(uint32_t completed, CHIP_ERROR error)
{
    StackLock lock;
    const bool activeChanged  = mVisible.active.Changed(mPoll.active);
    const bool pendingChanged = mVisible.pending.Changed(mPoll.pending);
    const bool wasAttached    = IsAttached(mVisible.state.role);
    const bool wasEnabled     = mVisible.state.interface_up;
    if (mPoll.stateError != ESP_OK)
    {
        mPoll.state = mVisible.state;
    }
    mVisible = mPoll;
    if (mListener)
    {
        if (wasEnabled != mVisible.state.interface_up)
        {
            mListener->OnInterfaceEnabledChanged(mVisible.state.interface_up);
        }
        if (activeChanged)
        {
            mListener->OnDatasetChanged(DatasetType::kActive);
        }
        if (pendingChanged)
        {
            mListener->OnDatasetChanged(DatasetType::kPending);
        }
    }
    const bool attached = IsAttached(mVisible.state.role);
    if (wasAttached != attached)
    {
        auto * delegate = GetDiagnosticDataProvider().GetThreadDiagnosticsDelegate();
        if (delegate)
        {
            using ConnectionStatus = ThreadNetworkDiagnostics::ConnectionStatusEnum;
            delegate->OnConnectionStatusChanged(attached ? ConnectionStatus::kConnected : ConnectionStatus::kNotConnected);
        }
    }
    if (completed != 0 && completed == mRequestId)
    {
        mRequestPending = false;
        if (auto * callback = mCompletion.Take(); callback != nullptr)
        {
            callback->Invoke(error);
        }
    }
}
