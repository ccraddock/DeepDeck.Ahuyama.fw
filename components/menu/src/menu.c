// Copyright 2020 Espressif Systems (Shanghai) PTE LTD
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "menu.h"
#include "keyboard_config.h"
#include "nvs_funcs.h"
#include "deepdeck_tasks.h"

void menu_command(encoder_state_t encoder_action)
{
  switch (encoder_action)
  {
  case ENC_DOWN:
    menu_event(MENU_UP);
    break;
  case ENC_UP:
    menu_event(MENU_DOWN);
    break;
  case ENC_BUT_SHORT_PRESS:
    menu_event(MENU_SELECT);
    break;
  case ENC_BUT_LONG_PRESS:
    menu_event(MENU_HOME);
    break;
  default:
    break;
  }
}

#ifdef SCREENSAVER_SECS
void menu_set_screensaver(uint16_t seconds)
{
  esp_err_t error;

  screensaver_set_timeout_sec(seconds);

  error = nvs_save_screensaver_secs(seconds);
  if (error != ESP_OK)
  {
    ESP_LOGE("MENU_SCREENSAVER", "could not save timeout: %s", esp_err_to_name(error));
  }
  else
  {
    ESP_LOGI("MENU_SCREENSAVER", "timeout set to %d sec", seconds);
  }
}
#endif

void menu_send_rgb_mode(uint8_t mode)
{
  rgb_mode_t led_mode;

  /* Defaults first: nvs_load_led_mode() only overwrites the keys that are
     actually in NVS, so on a device that has never saved them this used to
     leave most of the struct as whatever was on the stack. */
  rgb_mode_defaults(&led_mode);
  nvs_load_led_mode(&led_mode);

  led_mode.mode = mode;

  nvs_save_led_mode(led_mode);
  xQueueSend(keyled_q, &led_mode, 0);
}

void menu_set_brightness(uint8_t percent)
{
  rgb_mode_t led_mode;

  rgb_mode_defaults(&led_mode);
  nvs_load_led_mode(&led_mode);

  led_mode.brightness = percent;

  nvs_save_led_mode(led_mode);
  xQueueSend(keyled_q, &led_mode, 0);

  ESP_LOGI("MENU_LED", "brightness set to %d%%", percent);
}
