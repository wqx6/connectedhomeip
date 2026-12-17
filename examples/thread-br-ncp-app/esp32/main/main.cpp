/*
 * Copyright (c) 2026 Project CHIP Authors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "NcpThreadBorderRouter.h"

#include <algorithm>

#include <DeviceInfoProviderImpl.h>
#include <app/clusters/thread-border-router-management-server/CodegenIntegration.h>
#include <app/server/Server.h>
#include <common/CHIPDeviceManager.h>
#include <common/CommonDeviceCallbacks.h>
#include <common/Esp32AppServer.h>
#include <credentials/examples/DeviceAttestationCredsExample.h>
#include <lib/shell/Engine.h>
#include <lib/support/CodeUtils.h>
#include <lib/support/StringBuilder.h>
#include <platform/ConfigurationManager.h>
#include <platform/ESP32/ESP32Utils.h>
#include <setup_payload/OnboardingCodesUtil.h>
#include <shell_extension/launch.h>

#include <driver/gpio.h>
#include <esp_event.h>
#include <esp_mac.h>
#include <esp_openthread_ncp_cli.h>
#include <esp_rom_sys.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_vfs_eventfd.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mdns.h>
#include <ncp_update.h>
#include <nvs_flash.h>

using namespace chip;
using namespace chip::DeviceLayer;

NcpThreadBorderRouter gNcpThreadBorderRouter;

namespace {
constexpr gpio_num_t kNcpReset                   = GPIO_NUM_7;
constexpr gpio_num_t kNcpBoot                    = GPIO_NUM_8;
constexpr EndpointId kThreadBorderRouterEndpoint = 1;

CommonDeviceCallbacks sCallbacks;
DeviceInfoProviderImpl sDeviceInfoProvider;

void ResetNcp()
{
    const gpio_config_t pins = {
        .pin_bit_mask = (1ULL << kNcpReset) | (1ULL << kNcpBoot),
        .mode         = GPIO_MODE_OUTPUT_OD,
    };
    ESP_ERROR_CHECK(gpio_set_level(kNcpBoot, 1));
    ESP_ERROR_CHECK(gpio_set_level(kNcpReset, 0));
    ESP_ERROR_CHECK(gpio_config(&pins));
    esp_rom_delay_us(10000);
    ESP_ERROR_CHECK(gpio_set_level(kNcpReset, 1));
}

void FactoryResetNcp()
{
    // The H2 can reset before the CLI reports completion. Bound the wait independently of the Matter task.
    constexpr uint64_t kResetTimeoutUs = 5 * 1000 * 1000;
    const esp_timer_create_args_t args = {
        .callback =
            [](void *) {
                ChipLogError(AppServer, "Timed out waiting for NCP factory reset");
                esp_restart();
            },
        .name = "NcpReset",
    };
    esp_timer_handle_t timer;
    VerifyOrReturn(esp_timer_create(&args, &timer) == ESP_OK, ChipLogError(AppServer, "Cannot create NCP reset timer"));
    if (esp_timer_start_once(timer, kResetTimeoutUs) != ESP_OK)
    {
        ChipLogError(AppServer, "Cannot start NCP reset timer");
        esp_timer_delete(timer);
        return;
    }

    ChipLogProgress(AppServer, "Requesting NCP factory reset");
    char command[]  = "ot";
    char reset[]    = "factoryreset";
    char * argv[]   = { command, reset };
    esp_err_t error = esp_openthread_ncp_cli_execute(2, argv, false);
    while (error == ESP_ERR_NOT_FINISHED)
    {
        vTaskDelay(pdMS_TO_TICKS(100));
        error = esp_openthread_ncp_cli_execute(2, argv, false);
    }
    esp_timer_stop(timer);
    esp_timer_delete(timer);
    if (error != ESP_OK)
    {
        ChipLogError(AppServer, "NCP factory reset failed: %s", esp_err_to_name(error));
    }
}

void StartNcpHost()
{
    const esp_vfs_eventfd_config_t eventfd = { .max_fds = 1 };
    ESP_ERROR_CHECK(esp_vfs_eventfd_register(&eventfd));
    esp_openthread_ncp_host_config_t config = {
        .ncp_uart_config = {
            .port = UART_NUM_1,
            .uart_config = {
                .baud_rate = 460800,
                .data_bits = UART_DATA_8_BITS,
                .parity = UART_PARITY_DISABLE,
                .stop_bits = UART_STOP_BITS_1,
                .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
                .source_clk = UART_SCLK_DEFAULT,
            },
            .rx_pin = GPIO_NUM_17,
            .tx_pin = GPIO_NUM_18,
        },
        .ncp_hardware_reset = ResetNcp,
    };
    ESP_ERROR_CHECK(esp_ncp_update(&config));
    ESP_ERROR_CHECK(esp_openthread_ncp_host_init(&config));
    ConfigurationManagerImpl::SetFactoryResetCallback(FactoryResetNcp);

    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    StringBuilder<32> hostname;
    hostname.AddFormat("esp-ncp-br-%02x%02x%02x", mac[3], mac[4], mac[5]);
    ESP_ERROR_CHECK(mdns_init());
    ESP_ERROR_CHECK(mdns_hostname_set(hostname.c_str()));
}

void InitServer(intptr_t)
{
    PrintOnboardingCodes(RendezvousInformationFlags(RendezvousInformationFlag::kBLE));
    Esp32AppServer::Init();
    auto & server = Server::GetInstance();
    static app::Clusters::ThreadBorderRouterManagement::ServerInstance borderRouter(
        kThreadBorderRouterEndpoint, gNcpThreadBorderRouter, server.GetFailSafeContext());
    VerifyOrDie(borderRouter.Init() == CHIP_NO_ERROR);
    gNcpThreadBorderRouter.Restore(server.GetFabricTable().FabricCount() != 0);
}

CHIP_ERROR RunOpenThreadCommand(int argc, char ** argv)
{
    if (argc > 0 && strcmp(argv[0], "ncp") == 0)
    {
        return esp_ncp_update_cli(argc - 1, argv + 1) == 0 ? CHIP_NO_ERROR : CHIP_ERROR_INTERNAL;
    }
    VerifyOrReturnError(argc > 0 && argc <= CONFIG_CHIP_SHELL_CMD_LINE_ARG_MAX_COUNT, CHIP_ERROR_INVALID_ARGUMENT);
    char command[] = "ot";
    char * remote[CONFIG_CHIP_SHELL_CMD_LINE_ARG_MAX_COUNT + 1];
    remote[0] = command;
    std::copy_n(argv, argc, remote + 1);
    return Internal::ESP32Utils::MapError(esp_openthread_ncp_cli_execute(argc + 1, remote, true));
}
} // namespace

extern "C" void app_main()
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    VerifyOrDie(Internal::ESP32Utils::InitWiFiStack() == CHIP_NO_ERROR);
    StartNcpHost();

    SetDeviceInfoProvider(&sDeviceInfoProvider);
    Credentials::SetDeviceAttestationCredentialsProvider(Credentials::Examples::GetExampleDACProvider());
    const CHIP_ERROR deviceError = DeviceManager::CHIPDeviceManager::GetInstance().Init(&sCallbacks);
    VerifyOrDieWithMsg(deviceError == CHIP_NO_ERROR, AppServer, "Matter device initialization failed: %" CHIP_ERROR_FORMAT,
                      deviceError.Format());
    auto * wifi = esp_netif_get_handle_from_ifkey(Internal::ESP32Utils::kDefaultWiFiStationNetifKey);
    const esp_err_t routerError = gNcpThreadBorderRouter.Start(wifi);
    VerifyOrDieWithMsg(routerError == ESP_OK, AppServer, "Thread Border Router initialization failed: %s",
                      esp_err_to_name(routerError));
    VerifyOrDie(PlatformMgr().ScheduleWork(InitServer) == CHIP_NO_ERROR);

    static Shell::shell_command_t commands[] = { { RunOpenThreadCommand, "otcli", "Run an OpenThread NCP command" } };
    Shell::Engine::Root().RegisterCommands(commands, 1);
    LaunchShell();
}
