#pragma once


#define paramDelay(time) (uint32_t)( \
            (time & 0xC000) == 0xC000 ? (time & 0x3FFF) * 100 : \
            (time & 0xC000) == 0x0000 ? (time & 0x3FFF) * 1000 : \
            (time & 0xC000) == 0x4000 ? (time & 0x3FFF) * 60000 : \
            (time & 0xC000) == 0x8000 ? ((time & 0x3FFF) > 1000 ? 3600000 : \
                                         (time & 0x3FFF) * 3600000 ) : 0 )
                                             
// Parameter with single occurrence
#define Send_request_delay_between_status_objects  2      // 8 Bits, Bit 7-0
#define Night_mode                          11      // 4 Bits, Bit 7-4
#define     Night_modeMask 0xF0
#define     Night_modeShift 4
#define Proximity_function                  12      // 4 Bits, Bit 3-0
#define     Proximity_functionMask 0x0F
#define     Proximity_functionShift 0
#define Cyclically_send_date_and_time_0_255_0_inactive  6      // uint8_t
#define Delay_time_for_back_to_homepage_after_no_operation  7      // uint8_t
#define Screen_brightness_can_be_changed_via_bus 11      // 4 Bits, Bit 3-0
#define     Screen_brightness_can_be_changed_via_busMask 0x0F
#define     Screen_brightness_can_be_changed_via_busShift 0
#define Security_pin_code                   16      // 4 Bits, Bit 3-0
#define     Security_pin_codeMask 0x0F
#define     Security_pin_codeShift 0
#define Polarity_of_normal_night_mode       42      // 4 Bits, Bit 3-0
#define     Polarity_of_normal_night_modeMask 0x0F
#define     Polarity_of_normal_night_modeShift 0
#define Switchover_normal_night_mode        42      // 4 Bits, Bit 7-4
#define     Switchover_normal_night_modeMask 0xF0
#define     Switchover_normal_night_modeShift 4
#define Normal_night_mode_need_send_read_request 43      // 4 Bits, Bit 3-0
#define     Normal_night_mode_need_send_read_requestMask 0x0F
#define     Normal_night_mode_need_send_read_requestShift 0
#define Time_for_switch_to_night_at         34      // 24 Bits, Bit 31-8
#define     Time_for_switch_to_night_atMask 0xFFFFFF00
#define     Time_for_switch_to_night_atShift 8
#define Time_for_switch_to_normal_day_at    37      // 24 Bits, Bit 31-8
#define     Time_for_switch_to_normal_day_atMask 0xFFFFFF00
#define     Time_for_switch_to_normal_day_atShift 8
#define Latitude_longitude_setting_location 240      // char*, 18 Byte
#define     Latitude_longitude_setting_locationLength 18
#define Latitude                            48      // 4 Bits, Bit 3-0
#define     LatitudeMask 0x0F
#define     LatitudeShift 0
#define Latitude_in_degrees_0_90            49      // uint8_t
#define Latitude_in_minutes_0_59            50      // uint8_t
#define Longitude                           48      // 4 Bits, Bit 7-4
#define     LongitudeMask 0xF0
#define     LongitudeShift 4
#define Longitude_in_degrees_0_180          51      // uint8_t
#define Longitude_in_minutes_0_59           52      // uint8_t
#define Time_difference_from_Universal_Time_UTC 53      // 8 Bits, Bit 7-0
#define Switching_time_move_to_night_128_127_min 40      // int8_t
#define Switching_time_move_to_day_128_127_min 41      // int8_t
#define Summer_time                         64      // 4 Bits, Bit 7-4
#define     Summer_timeMask 0xF0
#define     Summer_timeShift 4
#define Start_at_month                      65      // 8 Bits, Bit 7-0
#define Start_at_week                       66      // 8 Bits, Bit 7-0
#define Start_at_hour_minute                68      // 24 Bits, Bit 31-8
#define     Start_at_hour_minuteMask 0xFFFFFF00
#define     Start_at_hour_minuteShift 8
#define End_at_month                        71      // 8 Bits, Bit 7-0
#define End_at_week                         72      // 8 Bits, Bit 7-0
#define End_at_hour_minute                  74      // 24 Bits, Bit 31-8
#define     End_at_hour_minuteMask 0xFFFFFF00
#define     End_at_hour_minuteShift 8
#define The_Proximity_function_triggered_via 80      // 8 Bits, Bit 7-0
#define Object_type_of_output_value         82      // 8 Bits, Bit 7-0
#define Proximity_Sensitivity               81      // 8 Bits, Bit 7-0
#define Delay_time_for_sending_0_65535_s    85      // uint16_t
#define Number_of_pages_Max_15              4416      // uint8_t
#define Number_of_channels                  5152      // uint8_t
#define Send_delay_after_voltage_recovery_0_15_s  1      // uint8_t
#define Send_cycle_of_In_operation_telegram  3      // uint8_t
#define Delay_time_for_exiting_setting_status  4      // 8 Bits, Bit 7-0
#define Interface_Language                   9      // 8 Bits, Bit 7-0
#define Temperature_display_units            8      // 8 Bits, Bit 7-0
#define Display_mode                         0      // 4 Bits, Bit 7-4
#define     Display_modeMask 0xF0
#define     Display_modeShift 4
#define Long_operation_for_touch_after       5      // 8 Bits, Bit 7-0
#define Temperature_calibration             336      // 8 Bits, Bit 7-0
#define Send_temperature_when_the_result_change_by 337      // 8 Bits, Bit 7-0
#define Cyclically_send_temperature         338      // uint8_t
#define Threshold_value_for_low_temperature_alarm_0_15 339      // 8 Bits, Bit 7-0
#define Threshold_value_for_high_temperature_alarm 340      // 8 Bits, Bit 7-0
#define P_1st_Logic_function                352      // 4 Bits, Bit 3-0
#define     P_1st_Logic_functionMask 0x0F
#define     P_1st_Logic_functionShift 0
#define Scene_Group_1_Function              736      // 4 Bits, Bit 3-0
#define     Scene_Group_1_FunctionMask 0x0F
#define     Scene_Group_1_FunctionShift 0
#define P_2nd_Logic_function                400      // 4 Bits, Bit 3-0
#define     P_2nd_Logic_functionMask 0x0F
#define     P_2nd_Logic_functionShift 0
#define P_3rd_Logic_function                448      // 4 Bits, Bit 3-0
#define     P_3rd_Logic_functionMask 0x0F
#define     P_3rd_Logic_functionShift 0
#define P_4th_Logic_function                496      // 4 Bits, Bit 3-0
#define     P_4th_Logic_functionMask 0x0F
#define     P_4th_Logic_functionShift 0
#define P_5th_Logic_function                544      // 4 Bits, Bit 3-0
#define     P_5th_Logic_functionMask 0x0F
#define     P_5th_Logic_functionShift 0
#define P_6th_Logic_function                592      // 4 Bits, Bit 3-0
#define     P_6th_Logic_functionMask 0x0F
#define     P_6th_Logic_functionShift 0
#define P_7th_Logic_function                640      // 4 Bits, Bit 3-0
#define     P_7th_Logic_functionMask 0x0F
#define     P_7th_Logic_functionShift 0
#define P_8th_Logic_function                688      // 4 Bits, Bit 3-0
#define     P_8th_Logic_functionMask 0x0F
#define     P_8th_Logic_functionShift 0
#define Scene_Group_2_Function              1008      // 4 Bits, Bit 3-0
#define     Scene_Group_2_FunctionMask 0x0F
#define     Scene_Group_2_FunctionShift 0
#define Scene_Group_3_Function              1280      // 4 Bits, Bit 3-0
#define     Scene_Group_3_FunctionMask 0x0F
#define     Scene_Group_3_FunctionShift 0
#define Scene_Group_4_Function              1552      // 4 Bits, Bit 3-0
#define     Scene_Group_4_FunctionMask 0x0F
#define     Scene_Group_4_FunctionShift 0
#define Scene_Group_5_Function              1824      // 4 Bits, Bit 3-0
#define     Scene_Group_5_FunctionMask 0x0F
#define     Scene_Group_5_FunctionShift 0
#define Scene_Group_6_Function              2096      // 4 Bits, Bit 3-0
#define     Scene_Group_6_FunctionMask 0x0F
#define     Scene_Group_6_FunctionShift 0
#define Scene_Group_7_Function              2368      // 4 Bits, Bit 3-0
#define     Scene_Group_7_FunctionMask 0x0F
#define     Scene_Group_7_FunctionShift 0
#define Scene_Group_8_Function              2640      // 4 Bits, Bit 3-0
#define     Scene_Group_8_FunctionMask 0x0F
#define     Scene_Group_8_FunctionShift 0
#define Start_at_day                        67      // 8 Bits, Bit 7-0
#define End_at_day                          73      // 8 Bits, Bit 7-0
#define HVAC_controller                     96      // 4 Bits, Bit 3-0
#define     HVAC_controllerMask 0x0F
#define     HVAC_controllerShift 0
#define Logic_function                      98      // 4 Bits, Bit 3-0
#define     Logic_functionMask 0x0F
#define     Logic_functionShift 0
#define Scene_group_function                98      // 4 Bits, Bit 7-4
#define     Scene_group_functionMask 0xF0
#define     Scene_group_functionShift 4
#define Date_display_format                 10      // 4 Bits, Bit 7-4
#define     Date_display_formatMask 0xF0
#define     Date_display_formatShift 4
#define Send_alarm_telegram_for_low_high_temperature 341      // 4 Bits, Bit 3-0
#define     Send_alarm_telegram_for_low_high_temperatureMask 0x0F
#define     Send_alarm_telegram_for_low_high_temperatureShift 0
#define Number_of_controllers               108      // uint8_t
#define Human_Centric_Lighting_HCL          96      // 4 Bits, Bit 7-4
#define     Human_Centric_Lighting_HCLMask 0xF0
#define     Human_Centric_Lighting_HCLShift 4
#define Switching_time                      3584      // 2 Bits, Bit 1-0
#define     Switching_timeMask 0x03
#define     Switching_timeShift 0
#define HCL_behavior_after_voltage_recovery 3584      // 2 Bits, Bit 7-6
#define     HCL_behavior_after_voltage_recoveryMask 0xC0
#define     HCL_behavior_after_voltage_recoveryShift 6
#define HCL_behavior_at_receive_switch_telegram_Off 3585      // 4 Bits, Bit 3-0
#define     HCL_behavior_at_receive_switch_telegram_OffMask 0x0F
#define     HCL_behavior_at_receive_switch_telegram_OffShift 0
#define HCL_behavior_at_receive_other_telegram_from_bus 3585      // 4 Bits, Bit 7-4
#define     HCL_behavior_at_receive_other_telegram_from_busMask 0xF0
#define     HCL_behavior_at_receive_other_telegram_from_busShift 4
#define Colour_temperature_control_type     3584      // 2 Bits, Bit 5-4
#define     Colour_temperature_control_typeMask 0x30
#define     Colour_temperature_control_typeShift 4
#define Control_brightness_via_HCL          3584      // 1 Bit, Bit 2
#define     Control_brightness_via_HCLMask 0x04
#define     Control_brightness_via_HCLShift 2
#define Time_1                              3600      // 1 Bit, Bit 0
#define     Time_1Mask 0x01
#define     Time_1Shift 0
#define Colour_temperature_preset           3604      // uint16_t
#define Brightness_preset                   3606      // 8 Bits, Bit 7-0
#define Time_2                              3608      // 1 Bit, Bit 0
#define     Time_2Mask 0x01
#define     Time_2Shift 0
#define Colour_temperature_preset_2         3612      // uint16_t
#define Brightness_preset_2                 3614      // 8 Bits, Bit 7-0
#define Time_3                              3616      // 1 Bit, Bit 0
#define     Time_3Mask 0x01
#define     Time_3Shift 0
#define Colour_temperature_preset_3         3620      // uint16_t
#define Brightness_preset_3                 3622      // 8 Bits, Bit 7-0
#define Time_4                              3624      // 1 Bit, Bit 0
#define     Time_4Mask 0x01
#define     Time_4Shift 0
#define Colour_temperature_preset_4         3628      // uint16_t
#define Brightness_preset_4                 3630      // 8 Bits, Bit 7-0
#define Time_5                              3632      // 1 Bit, Bit 0
#define     Time_5Mask 0x01
#define     Time_5Shift 0
#define Colour_temperature_preset_5         3636      // uint16_t
#define Brightness_preset_5                 3638      // 8 Bits, Bit 7-0
#define Time_6                              3640      // 1 Bit, Bit 0
#define     Time_6Mask 0x01
#define     Time_6Shift 0
#define Colour_temperature_preset_6         3644      // uint16_t
#define Brightness_preset_6                 3646      // 8 Bits, Bit 7-0
#define Time_7                              3648      // 1 Bit, Bit 0
#define     Time_7Mask 0x01
#define     Time_7Shift 0
#define Colour_temperature_preset_7         3652      // uint16_t
#define Brightness_preset_7                 3654      // 8 Bits, Bit 7-0
#define Time_8                              3656      // 1 Bit, Bit 0
#define     Time_8Mask 0x01
#define     Time_8Shift 0
#define Colour_temperature_preset_8         3660      // uint16_t
#define Brightness_preset_8                 3662      // 8 Bits, Bit 7-0
#define Time_9                              3664      // 1 Bit, Bit 0
#define     Time_9Mask 0x01
#define     Time_9Shift 0
#define Colour_temperature_preset_9         3668      // uint16_t
#define Brightness_preset_9                 3670      // 8 Bits, Bit 7-0
#define Time_10                             3672      // 1 Bit, Bit 0
#define     Time_10Mask 0x01
#define     Time_10Shift 0
#define Colour_temperature_preset_10        3676      // uint16_t
#define Brightness_preset_10                3678      // 8 Bits, Bit 7-0
#define Schedule_function                   97      // 4 Bits, Bit 3-0
#define     Schedule_functionMask 0x0F
#define     Schedule_functionShift 0
#define Number_of_schedules                 109      // uint8_t
#define Channel_status_object_read_request_after_restart 5153      // 4 Bits, Bit 3-0
#define     Channel_status_object_read_request_after_restartMask 0x0F
#define     Channel_status_object_read_request_after_restartShift 0
#define Time_period_request_for_common_1_0_255_0_inactive 5154      // uint8_t
#define Time_period_request_for_common_2_0_255_0_inactive 5155      // uint8_t
#define Time_period_request_for_common_3_0_255_0_inactive 5156      // uint8_t
#define Time_period_request_for_common_4_0_255_0_inactive 5157      // uint8_t
#define Time_period_request_for_common_5_0_255_0_inactive 5158      // uint8_t
#define Time_period_request_for_common_6_0_255_0_inactive 5159      // uint8_t
#define Time_period_request_for_common_7_0_255_0_inactive 5160      // uint8_t
#define Time_period_request_for_common_8_0_255_0_inactive 5161      // uint8_t
#define Time_period_request_for_common_9_0_255_0_inactive 5162      // uint8_t
#define Time_period_request_for_common_10_0_255_0_inactive 5163      // uint8_t
#define Number_of_level                     5168      // 8 Bits, Bit 7-0
#define Colour_setting                      5170      // 4 Bits, Bit 7-4
#define     Colour_settingMask 0xF0
#define     Colour_settingShift 4
#define Threshold_for_level_0_level_1       5184      // uint16_t
#define Colour_setting_1                    5186      // 4 Bits, Bit 7-4
#define     Colour_setting_1Mask 0xF0
#define     Colour_setting_1Shift 4
#define Threshold_for_level_1_level_2       5200      // uint16_t
#define Colour_setting_2                    5202      // 4 Bits, Bit 7-4
#define     Colour_setting_2Mask 0xF0
#define     Colour_setting_2Shift 4
#define Threshold_for_level_2_level_3       5216      // uint16_t
#define Colour_setting_3                    5218      // 4 Bits, Bit 7-4
#define     Colour_setting_3Mask 0xF0
#define     Colour_setting_3Shift 4
#define Threshold_for_level_3_level_4       5232      // uint16_t
#define Colour_setting_4                    5234      // 4 Bits, Bit 7-4
#define     Colour_setting_4Mask 0xF0
#define     Colour_setting_4Shift 4
#define Threshold_for_level_4_level_5       5248      // uint16_t
#define Colour_setting_5                    5250      // 4 Bits, Bit 7-4
#define     Colour_setting_5Mask 0xF0
#define     Colour_setting_5Shift 4
#define Number_of_level_2                   5264      // 8 Bits, Bit 7-0
#define Colour_setting_6                    5266      // 4 Bits, Bit 7-4
#define     Colour_setting_6Mask 0xF0
#define     Colour_setting_6Shift 4
#define Threshold_for_level_0_level_1_2     5280      // uint16_t
#define Colour_setting_1_2                  5282      // 4 Bits, Bit 7-4
#define     Colour_setting_1_2Mask 0xF0
#define     Colour_setting_1_2Shift 4
#define Threshold_for_level_1_level_2_2     5296      // uint16_t
#define Colour_setting_2_2                  5298      // 4 Bits, Bit 7-4
#define     Colour_setting_2_2Mask 0xF0
#define     Colour_setting_2_2Shift 4
#define Threshold_for_level_2_level_3_2     5312      // uint16_t
#define Colour_setting_3_2                  5314      // 4 Bits, Bit 7-4
#define     Colour_setting_3_2Mask 0xF0
#define     Colour_setting_3_2Shift 4
#define Threshold_for_level_3_level_4_2     5328      // uint16_t
#define Colour_setting_4_2                  5330      // 4 Bits, Bit 7-4
#define     Colour_setting_4_2Mask 0xF0
#define     Colour_setting_4_2Shift 4
#define Threshold_for_level_4_level_5_2     5344      // uint16_t
#define Colour_setting_5_2                  5346      // 4 Bits, Bit 7-4
#define     Colour_setting_5_2Mask 0xF0
#define     Colour_setting_5_2Shift 4
#define Number_of_level_3                   5360      // 8 Bits, Bit 7-0
#define Colour_setting_7                    5362      // 4 Bits, Bit 7-4
#define     Colour_setting_7Mask 0xF0
#define     Colour_setting_7Shift 4
#define Threshold_for_level_0_level_1_3     5376      // uint16_t
#define Colour_setting_1_3                  5378      // 4 Bits, Bit 7-4
#define     Colour_setting_1_3Mask 0xF0
#define     Colour_setting_1_3Shift 4
#define Threshold_for_level_1_level_2_3     5392      // uint16_t
#define Colour_setting_2_3                  5394      // 4 Bits, Bit 7-4
#define     Colour_setting_2_3Mask 0xF0
#define     Colour_setting_2_3Shift 4
#define Threshold_for_level_2_level_3_3     5408      // uint16_t
#define Colour_setting_3_3                  5410      // 4 Bits, Bit 7-4
#define     Colour_setting_3_3Mask 0xF0
#define     Colour_setting_3_3Shift 4
#define Threshold_for_level_3_level_4_3     5424      // uint16_t
#define Colour_setting_4_3                  5426      // 4 Bits, Bit 7-4
#define     Colour_setting_4_3Mask 0xF0
#define     Colour_setting_4_3Shift 4
#define Threshold_for_level_4_level_5_3     5440      // uint16_t
#define Colour_setting_5_3                  5442      // 4 Bits, Bit 7-4
#define     Colour_setting_5_3Mask 0xF0
#define     Colour_setting_5_3Shift 4
#define Common_pin_code                     17      // uint8_t
#define Common_pin_code_1                   18      // uint8_t
#define Common_pin_code_2                   19      // uint8_t
#define Common_pin_code_3                   20      // uint8_t
#define Language_name                       258      // char*, 12 Byte
#define     Language_nameLength 12
#define Input_1                             13183      // 4 Bits, Bit 3-0
#define     Input_1Mask 0x0F
#define     Input_1Shift 0
#define Display_function                    13329      // 8 Bits, Bit 7-0
#define Function_description_max_18char     13348      // char*, 18 Byte
#define     Function_description_max_18charLength 18
#define Time_period_for_request_external_sensor_0_255_min 13332      // uint8_t
#define Temperature_display_units_2         184      // 8 Bits, Bit 7-0
#define Status_text_for_no_rain_0_OFF       13342      // char*, 6 Byte
#define     Status_text_for_no_rain_0_OFFLength 6
#define Associated_function_1               291      // 8 Bits, Bit 7-0
#define Associated_function_2               293      // 8 Bits, Bit 7-0
#define Associated_function_3               295      // 8 Bits, Bit 7-0
#define Associated_function_4               297      // 8 Bits, Bit 7-0
#define Output_value_1                      83      // 8 Bits, Bit 7-0
#define Output_value_3                      83      // uint8_t
#define Output_value                        83      // 8 Bits, Bit 7-0
#define Output_value_2                      83      // uint8_t
#define Object_datatype_of_display_brightness 13328      // 4 Bits, Bit 7-4
#define     Object_datatype_of_display_brightnessMask 0xF0
#define     Object_datatype_of_display_brightnessShift 4
#define Object_datatype_of_display_CO2      13328      // 4 Bits, Bit 7-4
#define     Object_datatype_of_display_CO2Mask 0xF0
#define     Object_datatype_of_display_CO2Shift 4
#define Object_datatype_of_display_VOC      13328      // 4 Bits, Bit 7-4
#define     Object_datatype_of_display_VOCMask 0xF0
#define     Object_datatype_of_display_VOCShift 4
#define Object_datatype_of_display_wind_speed 13328      // 4 Bits, Bit 7-4
#define     Object_datatype_of_display_wind_speedMask 0xF0
#define     Object_datatype_of_display_wind_speedShift 4
#define Object_datatype_of_display_PM2_5    13328      // 4 Bits, Bit 7-4
#define     Object_datatype_of_display_PM2_5Mask 0xF0
#define     Object_datatype_of_display_PM2_5Shift 4
#define Text_for_unit                       13336      // char*, 3 Byte
#define     Text_for_unitLength 3
#define Status_text_for_rain_1_ON           13336      // char*, 6 Byte
#define     Status_text_for_rain_1_ONLength 6
#define Text_for_unit_Voc_co2               13336      // char*, 6 Byte
#define     Text_for_unit_Voc_co2Length 6
#define Time_1_2                            3601      // 8 Bits, Bit 7-0
#define Time                                3601      // 8 Bits, Bit 7-0
#define Time_11                             3609      // 8 Bits, Bit 7-0
#define Time_1_3                            3609      // 8 Bits, Bit 7-0
#define Time_12                             3617      // 8 Bits, Bit 7-0
#define Time_1_4                            3617      // 8 Bits, Bit 7-0
#define Time_13                             3625      // 8 Bits, Bit 7-0
#define Time_1_5                            3625      // 8 Bits, Bit 7-0
#define Time_1_6                            3633      // 8 Bits, Bit 7-0
#define Time_14                             3633      // 8 Bits, Bit 7-0
#define Time_15                             3641      // 8 Bits, Bit 7-0
#define Time_1_7                            3641      // 8 Bits, Bit 7-0
#define Time_16                             3649      // 8 Bits, Bit 7-0
#define Time_1_8                            3649      // 8 Bits, Bit 7-0
#define Time_17                             3657      // 8 Bits, Bit 7-0
#define Time_1_9                            3657      // 8 Bits, Bit 7-0
#define Time_18                             3665      // 8 Bits, Bit 7-0
#define Time_1_10                           3665      // 8 Bits, Bit 7-0
#define Time_1_11                           3673      // 8 Bits, Bit 7-0
#define Time_19                             3673      // 8 Bits, Bit 7-0
#define Input_2                             13231      // 4 Bits, Bit 3-0
#define     Input_2Mask 0x0F
#define     Input_2Shift 0
#define Input_3                             13279      // 4 Bits, Bit 3-0
#define     Input_3Mask 0x0F
#define     Input_3Shift 0
#define Input_4                             13327      // 4 Bits, Bit 3-0
#define     Input_4Mask 0x0F
#define     Input_4Shift 0
#define Input_interface                     99      // 4 Bits, Bit 3-0
#define     Input_interfaceMask 0x0F
#define     Input_interfaceShift 0
#define Humidity_calibration                342      // 8 Bits, Bit 7-0
#define Send_humidity_when_the_result_change_by_0_20 343      // uint8_t
#define Cyclically_send_humidity_0_255_0_inactive 344      // uint8_t
#define Threshold_value_for_low_humidity_alarm_5_20 345      // uint8_t
#define Threshold_value_for_high_humidity_alarm_70_85 346      // uint8_t
#define Send_alarm_telegram_for_low_high_humidity 347      // 4 Bits, Bit 3-0
#define     Send_alarm_telegram_for_low_high_humidityMask 0x0F
#define     Send_alarm_telegram_for_low_high_humidityShift 0
#define Voice_reminder_function             97      // 4 Bits, Bit 7-4
#define     Voice_reminder_functionMask 0xF0
#define     Voice_reminder_functionShift 4
#define Number_of_voice_reminders_Max_8     111      // uint8_t
#define Display_function_2                  13369      // 8 Bits, Bit 7-0
#define Function_description_max_18char_2   13388      // char*, 18 Byte
#define     Function_description_max_18char_2Length 18
#define Time_period_for_request_external_sensor_0_255_min_2 13372      // uint8_t
#define Temperature_display_units_3         224      // 8 Bits, Bit 7-0
#define Status_text_for_no_rain_0_OFF_2     13382      // char*, 6 Byte
#define     Status_text_for_no_rain_0_OFF_2Length 6
#define Text_for_unit_2                     13376      // char*, 3 Byte
#define     Text_for_unit_2Length 3
#define Status_text_for_rain_1_ON_2         13376      // char*, 6 Byte
#define     Status_text_for_rain_1_ON_2Length 6
#define Text_for_unit_Voc_co2_2             13376      // char*, 6 Byte
#define     Text_for_unit_Voc_co2_2Length 6
#define Object_datatype_of_display_VOC_2    13368      // 4 Bits, Bit 7-4
#define     Object_datatype_of_display_VOC_2Mask 0xF0
#define     Object_datatype_of_display_VOC_2Shift 4
#define Object_datatype_of_display_CO2_2    13368      // 4 Bits, Bit 7-4
#define     Object_datatype_of_display_CO2_2Mask 0xF0
#define     Object_datatype_of_display_CO2_2Shift 4
#define Object_datatype_of_display_brightness_2 13368      // 4 Bits, Bit 7-4
#define     Object_datatype_of_display_brightness_2Mask 0xF0
#define     Object_datatype_of_display_brightness_2Shift 4
#define Object_datatype_of_display_wind_speed_2 13368      // 4 Bits, Bit 7-4
#define     Object_datatype_of_display_wind_speed_2Mask 0xF0
#define     Object_datatype_of_display_wind_speed_2Shift 4
#define Object_datatype_of_display_PM2_5_2  13368      // 4 Bits, Bit 7-4
#define     Object_datatype_of_display_PM2_5_2Mask 0xF0
#define     Object_datatype_of_display_PM2_5_2Shift 4
#define LLM_service_provider                13408      // 8 Bits, Bit 7-0
#define LLM_api_key                         13416      // char*, 128 Byte
#define     LLM_api_keyLength 128
#define LLM_model_name                      13544      // char*, 64 Byte
#define     LLM_model_nameLength 64
#define LLM_base_url                        13608      // char*, 128 Byte
#define     LLM_base_urlLength 128
#define Voice_assistant_enable              13736      // 8 Bits, Bit 7-0
#define Voice_api_key                       13744      // char*, 128 Byte
#define     Voice_api_keyLength 128
#define Voice_asr_url                       13872      // char*, 128 Byte
#define     Voice_asr_urlLength 128
#define Voice_asr_model                     14000      // char*, 64 Byte
#define     Voice_asr_modelLength 64
#define Voice_tts_url                       14064      // char*, 128 Byte
#define     Voice_tts_urlLength 128
#define Voice_tts_model                     14192      // char*, 64 Byte
#define     Voice_tts_modelLength 64
#define Voice_tts_voice                     14256      // char*, 32 Byte
#define     Voice_tts_voiceLength 32

// Send request delay between status objects
#define ParamSend_request_delay_between_status_objects (knx.paramByte(Send_request_delay_between_status_objects))
// Night mode
#define ParamNight_mode                          ((knx.paramByte(Night_mode) & Night_modeMask) >> Night_modeShift)
// Proximity function
#define ParamProximity_function                  (knx.paramByte(Proximity_function) & Proximity_functionMask)
// Cyclically send date and time [0...255,0=inactive]
#define ParamCyclically_send_date_and_time_0_255_0_inactive (knx.paramByte(Cyclically_send_date_and_time_0_255_0_inactive))
// Delay time for back to homepage after no operation [0..255,0=inactive]
#define ParamDelay_time_for_back_to_homepage_after_no_operation (knx.paramByte(Delay_time_for_back_to_homepage_after_no_operation))
// Screen brightness can be changed via bus
#define ParamScreen_brightness_can_be_changed_via_bus (knx.paramByte(Screen_brightness_can_be_changed_via_bus) & Screen_brightness_can_be_changed_via_busMask)
// Security pin code
#define ParamSecurity_pin_code                   (knx.paramByte(Security_pin_code) & Security_pin_codeMask)
// Polarity of normal/night mode
#define ParamPolarity_of_normal_night_mode       (knx.paramByte(Polarity_of_normal_night_mode) & Polarity_of_normal_night_modeMask)
// Switchover normal/night mode
#define ParamSwitchover_normal_night_mode        ((knx.paramByte(Switchover_normal_night_mode) & Switchover_normal_night_modeMask) >> Switchover_normal_night_modeShift)
// Normal/night mode need send read request after voltage recovery
#define ParamNormal_night_mode_need_send_read_request (knx.paramByte(Normal_night_mode_need_send_read_request) & Normal_night_mode_need_send_read_requestMask)
// Time for switch to night at
#define ParamTime_for_switch_to_night_at         ((knx.paramInt(Time_for_switch_to_night_at) & Time_for_switch_to_night_atMask) >> Time_for_switch_to_night_atShift)
// Time for switch to normal(day) at
#define ParamTime_for_switch_to_normal_day_at    ((knx.paramInt(Time_for_switch_to_normal_day_at) & Time_for_switch_to_normal_day_atMask) >> Time_for_switch_to_normal_day_atShift)
// Latitude longitude setting location
#define ParamLatitude_longitude_setting_location (knx.paramData(Latitude_longitude_setting_location))
#define ParamLatitude_longitude_setting_locationStr (knx.paramString(Latitude_longitude_setting_location, Latitude_longitude_setting_locationLength))
// Latitude
#define ParamLatitude                            (knx.paramByte(Latitude) & LatitudeMask)
//     Latitude in degrees [0..90]
#define ParamLatitude_in_degrees_0_90            (knx.paramByte(Latitude_in_degrees_0_90))
//     Latitude in minutes [0..59]
#define ParamLatitude_in_minutes_0_59            (knx.paramByte(Latitude_in_minutes_0_59))
// Longitude
#define ParamLongitude                           ((knx.paramByte(Longitude) & LongitudeMask) >> LongitudeShift)
//     Longitude in degrees [0..180]
#define ParamLongitude_in_degrees_0_180          (knx.paramByte(Longitude_in_degrees_0_180))
//     Longitude in minutes [0..59]
#define ParamLongitude_in_minutes_0_59           (knx.paramByte(Longitude_in_minutes_0_59))
// Time difference from Universal Time (UTC + ...)
#define ParamTime_difference_from_Universal_Time_UTC (knx.paramByte(Time_difference_from_Universal_Time_UTC))
// Switching time move to night [-128..127]
#define ParamSwitching_time_move_to_night_128_127_min ((int8_t)knx.paramByte(Switching_time_move_to_night_128_127_min))
// Switching time move to day [-128..127]
#define ParamSwitching_time_move_to_day_128_127_min ((int8_t)knx.paramByte(Switching_time_move_to_day_128_127_min))
// Summer time
#define ParamSummer_time                         ((knx.paramByte(Summer_time) & Summer_timeMask) >> Summer_timeShift)
//     Start at month
#define ParamStart_at_month                      (knx.paramByte(Start_at_month))
//     Start at week
#define ParamStart_at_week                       (knx.paramByte(Start_at_week))
//     Start at hour: minute
#define ParamStart_at_hour_minute                ((knx.paramInt(Start_at_hour_minute) & Start_at_hour_minuteMask) >> Start_at_hour_minuteShift)
//     End at month
#define ParamEnd_at_month                        (knx.paramByte(End_at_month))
//     End at week
#define ParamEnd_at_week                         (knx.paramByte(End_at_week))
//     End at hour: minute
#define ParamEnd_at_hour_minute                  ((knx.paramInt(End_at_hour_minute) & End_at_hour_minuteMask) >> End_at_hour_minuteShift)
// The Proximity function triggered via
#define ParamThe_Proximity_function_triggered_via (knx.paramByte(The_Proximity_function_triggered_via))
// Object type of output value
#define ParamObject_type_of_output_value         (knx.paramByte(Object_type_of_output_value))
// Proximity Sensitivity
#define ParamProximity_Sensitivity               (knx.paramByte(Proximity_Sensitivity))
//     Delay time for sending [0..65535]
#define ParamDelay_time_for_sending_0_65535_s    (knx.paramWord(Delay_time_for_sending_0_65535_s))
// Number of pages (Max. 15)
#define ParamNumber_of_pages_Max_15              (knx.paramByte(Number_of_pages_Max_15))
// Number of channels (max. 80)
#define ParamNumber_of_channels                  (knx.paramByte(Number_of_channels))
// Send delay after voltage recovery [0..15]
#define ParamSend_delay_after_voltage_recovery_0_15_s (knx.paramByte(Send_delay_after_voltage_recovery_0_15_s))
// Send cycle of  In operation telegram [1..240,0=inactive]
#define ParamSend_cycle_of_In_operation_telegram (knx.paramByte(Send_cycle_of_In_operation_telegram))
// Delay time for exiting setting status
#define ParamDelay_time_for_exiting_setting_status (knx.paramByte(Delay_time_for_exiting_setting_status))
// Interface Language
#define ParamInterface_Language                  (knx.paramByte(Interface_Language))
// Temperature display units
#define ParamTemperature_display_units           (knx.paramByte(Temperature_display_units))
// Display mode
#define ParamDisplay_mode                        ((knx.paramByte(Display_mode) & Display_modeMask) >> Display_modeShift)
// Long operation for touch after
#define ParamLong_operation_for_touch_after      (knx.paramByte(Long_operation_for_touch_after))
// Temperature calibration
#define ParamTemperature_calibration             (knx.paramByte(Temperature_calibration))
// Send temperature when the result change by
#define ParamSend_temperature_when_the_result_change_by (knx.paramByte(Send_temperature_when_the_result_change_by))
// Cyclically send temperature [0..255,0=inactive]
#define ParamCyclically_send_temperature         (knx.paramByte(Cyclically_send_temperature))
//     Threshold value for low temperature alarm [0..15]
#define ParamThreshold_value_for_low_temperature_alarm_0_15 (knx.paramByte(Threshold_value_for_low_temperature_alarm_0_15))
//     Threshold value for high temperature alarm [30..45]
#define ParamThreshold_value_for_high_temperature_alarm (knx.paramByte(Threshold_value_for_high_temperature_alarm))
// 1st Logic function
#define ParamP_1st_Logic_function                (knx.paramByte(P_1st_Logic_function) & P_1st_Logic_functionMask)
// Scene Group 1 Function
#define ParamScene_Group_1_Function              (knx.paramByte(Scene_Group_1_Function) & Scene_Group_1_FunctionMask)
// 2nd Logic function
#define ParamP_2nd_Logic_function                (knx.paramByte(P_2nd_Logic_function) & P_2nd_Logic_functionMask)
// 3rd Logic function
#define ParamP_3rd_Logic_function                (knx.paramByte(P_3rd_Logic_function) & P_3rd_Logic_functionMask)
// 4th Logic function
#define ParamP_4th_Logic_function                (knx.paramByte(P_4th_Logic_function) & P_4th_Logic_functionMask)
// 5th Logic function
#define ParamP_5th_Logic_function                (knx.paramByte(P_5th_Logic_function) & P_5th_Logic_functionMask)
// 6th Logic function
#define ParamP_6th_Logic_function                (knx.paramByte(P_6th_Logic_function) & P_6th_Logic_functionMask)
// 7th Logic function
#define ParamP_7th_Logic_function                (knx.paramByte(P_7th_Logic_function) & P_7th_Logic_functionMask)
// 8th Logic function
#define ParamP_8th_Logic_function                (knx.paramByte(P_8th_Logic_function) & P_8th_Logic_functionMask)
// Scene Group 2 Function
#define ParamScene_Group_2_Function              (knx.paramByte(Scene_Group_2_Function) & Scene_Group_2_FunctionMask)
// Scene Group 3 Function
#define ParamScene_Group_3_Function              (knx.paramByte(Scene_Group_3_Function) & Scene_Group_3_FunctionMask)
// Scene Group 4 Function
#define ParamScene_Group_4_Function              (knx.paramByte(Scene_Group_4_Function) & Scene_Group_4_FunctionMask)
// Scene Group 5 Function
#define ParamScene_Group_5_Function              (knx.paramByte(Scene_Group_5_Function) & Scene_Group_5_FunctionMask)
// Scene Group 6 Function
#define ParamScene_Group_6_Function              (knx.paramByte(Scene_Group_6_Function) & Scene_Group_6_FunctionMask)
// Scene Group 7 Function
#define ParamScene_Group_7_Function              (knx.paramByte(Scene_Group_7_Function) & Scene_Group_7_FunctionMask)
// Scene Group 8 Function
#define ParamScene_Group_8_Function              (knx.paramByte(Scene_Group_8_Function) & Scene_Group_8_FunctionMask)
//     Start at day
#define ParamStart_at_day                        (knx.paramByte(Start_at_day))
//     End at day
#define ParamEnd_at_day                          (knx.paramByte(End_at_day))
// HVAC controller
#define ParamHVAC_controller                     (knx.paramByte(HVAC_controller) & HVAC_controllerMask)
// Logic function
#define ParamLogic_function                      (knx.paramByte(Logic_function) & Logic_functionMask)
// Scene group function
#define ParamScene_group_function                ((knx.paramByte(Scene_group_function) & Scene_group_functionMask) >> Scene_group_functionShift)
// Date display format
#define ParamDate_display_format                 ((knx.paramByte(Date_display_format) & Date_display_formatMask) >> Date_display_formatShift)
// Send alarm telegram for low/high temperature
#define ParamSend_alarm_telegram_for_low_high_temperature (knx.paramByte(Send_alarm_telegram_for_low_high_temperature) & Send_alarm_telegram_for_low_high_temperatureMask)
// Number of controllers (max. 6)
#define ParamNumber_of_controllers               (knx.paramByte(Number_of_controllers))
// Human Centric Lighting(HCL)
#define ParamHuman_Centric_Lighting_HCL          ((knx.paramByte(Human_Centric_Lighting_HCL) & Human_Centric_Lighting_HCLMask) >> Human_Centric_Lighting_HCLShift)
// Switching time
#define ParamSwitching_time                      (knx.paramByte(Switching_time) & Switching_timeMask)
// HCL behavior after voltage recovery
#define ParamHCL_behavior_after_voltage_recovery ((knx.paramByte(HCL_behavior_after_voltage_recovery) & HCL_behavior_after_voltage_recoveryMask) >> HCL_behavior_after_voltage_recoveryShift)
// HCL behavior at receiving switch control telegram "Off"
#define ParamHCL_behavior_at_receive_switch_telegram_Off (knx.paramByte(HCL_behavior_at_receive_switch_telegram_Off) & HCL_behavior_at_receive_switch_telegram_OffMask)
// HCL behavior at receiving other control telegram from bus
#define ParamHCL_behavior_at_receive_other_telegram_from_bus ((knx.paramByte(HCL_behavior_at_receive_other_telegram_from_bus) & HCL_behavior_at_receive_other_telegram_from_busMask) >> HCL_behavior_at_receive_other_telegram_from_busShift)
// Colour temperature control type
#define ParamColour_temperature_control_type     ((knx.paramByte(Colour_temperature_control_type) & Colour_temperature_control_typeMask) >> Colour_temperature_control_typeShift)
// Control brightness via HCL
#define ParamControl_brightness_via_HCL          ((bool)(knx.paramByte(Control_brightness_via_HCL) & Control_brightness_via_HCLMask))
// Time 1
#define ParamTime_1                              ((bool)(knx.paramByte(Time_1) & Time_1Mask))
//     Colour temperature preset
#define ParamColour_temperature_preset           (knx.paramWord(Colour_temperature_preset))
//     Brightness preset
#define ParamBrightness_preset                   (knx.paramByte(Brightness_preset))
// Time 2
#define ParamTime_2                              ((bool)(knx.paramByte(Time_2) & Time_2Mask))
//     Colour temperature preset
#define ParamColour_temperature_preset_2         (knx.paramWord(Colour_temperature_preset_2))
//     Brightness preset
#define ParamBrightness_preset_2                 (knx.paramByte(Brightness_preset_2))
// Time 3
#define ParamTime_3                              ((bool)(knx.paramByte(Time_3) & Time_3Mask))
//     Colour temperature preset
#define ParamColour_temperature_preset_3         (knx.paramWord(Colour_temperature_preset_3))
//     Brightness preset
#define ParamBrightness_preset_3                 (knx.paramByte(Brightness_preset_3))
// Time 4
#define ParamTime_4                              ((bool)(knx.paramByte(Time_4) & Time_4Mask))
//     Colour temperature preset
#define ParamColour_temperature_preset_4         (knx.paramWord(Colour_temperature_preset_4))
//     Brightness preset
#define ParamBrightness_preset_4                 (knx.paramByte(Brightness_preset_4))
// Time 5
#define ParamTime_5                              ((bool)(knx.paramByte(Time_5) & Time_5Mask))
//     Colour temperature preset
#define ParamColour_temperature_preset_5         (knx.paramWord(Colour_temperature_preset_5))
//     Brightness preset
#define ParamBrightness_preset_5                 (knx.paramByte(Brightness_preset_5))
// Time 6
#define ParamTime_6                              ((bool)(knx.paramByte(Time_6) & Time_6Mask))
//     Colour temperature preset
#define ParamColour_temperature_preset_6         (knx.paramWord(Colour_temperature_preset_6))
//     Brightness preset
#define ParamBrightness_preset_6                 (knx.paramByte(Brightness_preset_6))
// Time 7
#define ParamTime_7                              ((bool)(knx.paramByte(Time_7) & Time_7Mask))
//     Colour temperature preset
#define ParamColour_temperature_preset_7         (knx.paramWord(Colour_temperature_preset_7))
//     Brightness preset
#define ParamBrightness_preset_7                 (knx.paramByte(Brightness_preset_7))
// Time 8
#define ParamTime_8                              ((bool)(knx.paramByte(Time_8) & Time_8Mask))
//     Colour temperature preset
#define ParamColour_temperature_preset_8         (knx.paramWord(Colour_temperature_preset_8))
//     Brightness preset
#define ParamBrightness_preset_8                 (knx.paramByte(Brightness_preset_8))
// Time 9
#define ParamTime_9                              ((bool)(knx.paramByte(Time_9) & Time_9Mask))
//     Colour temperature preset
#define ParamColour_temperature_preset_9         (knx.paramWord(Colour_temperature_preset_9))
//     Brightness preset
#define ParamBrightness_preset_9                 (knx.paramByte(Brightness_preset_9))
// Time 10
#define ParamTime_10                             ((bool)(knx.paramByte(Time_10) & Time_10Mask))
//     Colour temperature preset
#define ParamColour_temperature_preset_10        (knx.paramWord(Colour_temperature_preset_10))
//     Brightness preset
#define ParamBrightness_preset_10                (knx.paramByte(Brightness_preset_10))
// Schedule function
#define ParamSchedule_function                   (knx.paramByte(Schedule_function) & Schedule_functionMask)
// Number of schedules (max.8)
#define ParamNumber_of_schedules                 (knx.paramByte(Number_of_schedules))
// Channel status object read request after restart 
#define ParamChannel_status_object_read_request_after_restart (knx.paramByte(Channel_status_object_read_request_after_restart) & Channel_status_object_read_request_after_restartMask)
// Time period request for common 1 [0..255,0=inactive] 
#define ParamTime_period_request_for_common_1_0_255_0_inactive (knx.paramByte(Time_period_request_for_common_1_0_255_0_inactive))
// Time period request for common 2 [0..255,0=inactive] 
#define ParamTime_period_request_for_common_2_0_255_0_inactive (knx.paramByte(Time_period_request_for_common_2_0_255_0_inactive))
// Time period request for common 3 [0..255,0=inactive] 
#define ParamTime_period_request_for_common_3_0_255_0_inactive (knx.paramByte(Time_period_request_for_common_3_0_255_0_inactive))
// Time period request for common 4 [0..255,0=inactive] 
#define ParamTime_period_request_for_common_4_0_255_0_inactive (knx.paramByte(Time_period_request_for_common_4_0_255_0_inactive))
// Time period request for common 5 [0..255,0=inactive] 
#define ParamTime_period_request_for_common_5_0_255_0_inactive (knx.paramByte(Time_period_request_for_common_5_0_255_0_inactive))
// Time period request for common 6 [0..255,0=inactive] 
#define ParamTime_period_request_for_common_6_0_255_0_inactive (knx.paramByte(Time_period_request_for_common_6_0_255_0_inactive))
// Time period request for common 7 [0..255,0=inactive] 
#define ParamTime_period_request_for_common_7_0_255_0_inactive (knx.paramByte(Time_period_request_for_common_7_0_255_0_inactive))
// Time period request for common 8 [0..255,0=inactive] 
#define ParamTime_period_request_for_common_8_0_255_0_inactive (knx.paramByte(Time_period_request_for_common_8_0_255_0_inactive))
// Time period request for common 9 [0..255,0=inactive] 
#define ParamTime_period_request_for_common_9_0_255_0_inactive (knx.paramByte(Time_period_request_for_common_9_0_255_0_inactive))
// Time period request for common 10 [0..255,0=inactive] 
#define ParamTime_period_request_for_common_10_0_255_0_inactive (knx.paramByte(Time_period_request_for_common_10_0_255_0_inactive))
// Number of level 
#define ParamNumber_of_level                     (knx.paramByte(Number_of_level))
//     Colour setting
#define ParamColour_setting                      ((knx.paramByte(Colour_setting) & Colour_settingMask) >> Colour_settingShift)
// Threshold for level 0<->level 1
#define ParamThreshold_for_level_0_level_1       (knx.paramWord(Threshold_for_level_0_level_1))
//     Colour setting
#define ParamColour_setting_1                    ((knx.paramByte(Colour_setting_1) & Colour_setting_1Mask) >> Colour_setting_1Shift)
// Threshold for level 1<->level 2
#define ParamThreshold_for_level_1_level_2       (knx.paramWord(Threshold_for_level_1_level_2))
//     Colour setting
#define ParamColour_setting_2                    ((knx.paramByte(Colour_setting_2) & Colour_setting_2Mask) >> Colour_setting_2Shift)
// Threshold for level 2<->level 3
#define ParamThreshold_for_level_2_level_3       (knx.paramWord(Threshold_for_level_2_level_3))
//     Colour setting
#define ParamColour_setting_3                    ((knx.paramByte(Colour_setting_3) & Colour_setting_3Mask) >> Colour_setting_3Shift)
// Threshold for level 3<->level 4
#define ParamThreshold_for_level_3_level_4       (knx.paramWord(Threshold_for_level_3_level_4))
//     Colour setting
#define ParamColour_setting_4                    ((knx.paramByte(Colour_setting_4) & Colour_setting_4Mask) >> Colour_setting_4Shift)
// Threshold for level 4<->level 5
#define ParamThreshold_for_level_4_level_5       (knx.paramWord(Threshold_for_level_4_level_5))
//     Colour setting
#define ParamColour_setting_5                    ((knx.paramByte(Colour_setting_5) & Colour_setting_5Mask) >> Colour_setting_5Shift)
// Number of level 
#define ParamNumber_of_level_2                   (knx.paramByte(Number_of_level_2))
//     Colour setting
#define ParamColour_setting_6                    ((knx.paramByte(Colour_setting_6) & Colour_setting_6Mask) >> Colour_setting_6Shift)
// Threshold for level 0<->level 1
#define ParamThreshold_for_level_0_level_1_2     (knx.paramWord(Threshold_for_level_0_level_1_2))
//     Colour setting
#define ParamColour_setting_1_2                  ((knx.paramByte(Colour_setting_1_2) & Colour_setting_1_2Mask) >> Colour_setting_1_2Shift)
// Threshold for level 1<->level 2
#define ParamThreshold_for_level_1_level_2_2     (knx.paramWord(Threshold_for_level_1_level_2_2))
//     Colour setting
#define ParamColour_setting_2_2                  ((knx.paramByte(Colour_setting_2_2) & Colour_setting_2_2Mask) >> Colour_setting_2_2Shift)
// Threshold for level 2<->level 3
#define ParamThreshold_for_level_2_level_3_2     (knx.paramWord(Threshold_for_level_2_level_3_2))
//     Colour setting
#define ParamColour_setting_3_2                  ((knx.paramByte(Colour_setting_3_2) & Colour_setting_3_2Mask) >> Colour_setting_3_2Shift)
// Threshold for level 3<->level 4
#define ParamThreshold_for_level_3_level_4_2     (knx.paramWord(Threshold_for_level_3_level_4_2))
//     Colour setting
#define ParamColour_setting_4_2                  ((knx.paramByte(Colour_setting_4_2) & Colour_setting_4_2Mask) >> Colour_setting_4_2Shift)
// Threshold for level 4<->level 5
#define ParamThreshold_for_level_4_level_5_2     (knx.paramWord(Threshold_for_level_4_level_5_2))
//     Colour setting
#define ParamColour_setting_5_2                  ((knx.paramByte(Colour_setting_5_2) & Colour_setting_5_2Mask) >> Colour_setting_5_2Shift)
// Number of level 
#define ParamNumber_of_level_3                   (knx.paramByte(Number_of_level_3))
//     Colour setting
#define ParamColour_setting_7                    ((knx.paramByte(Colour_setting_7) & Colour_setting_7Mask) >> Colour_setting_7Shift)
// Threshold for level 0<->level 1
#define ParamThreshold_for_level_0_level_1_3     (knx.paramWord(Threshold_for_level_0_level_1_3))
//     Colour setting
#define ParamColour_setting_1_3                  ((knx.paramByte(Colour_setting_1_3) & Colour_setting_1_3Mask) >> Colour_setting_1_3Shift)
// Threshold for level 1<->level 2
#define ParamThreshold_for_level_1_level_2_3     (knx.paramWord(Threshold_for_level_1_level_2_3))
//     Colour setting
#define ParamColour_setting_2_3                  ((knx.paramByte(Colour_setting_2_3) & Colour_setting_2_3Mask) >> Colour_setting_2_3Shift)
// Threshold for level 2<->level 3
#define ParamThreshold_for_level_2_level_3_3     (knx.paramWord(Threshold_for_level_2_level_3_3))
//     Colour setting
#define ParamColour_setting_3_3                  ((knx.paramByte(Colour_setting_3_3) & Colour_setting_3_3Mask) >> Colour_setting_3_3Shift)
// Threshold for level 3<->level 4
#define ParamThreshold_for_level_3_level_4_3     (knx.paramWord(Threshold_for_level_3_level_4_3))
//     Colour setting
#define ParamColour_setting_4_3                  ((knx.paramByte(Colour_setting_4_3) & Colour_setting_4_3Mask) >> Colour_setting_4_3Shift)
// Threshold for level 4<->level 5
#define ParamThreshold_for_level_4_level_5_3     (knx.paramWord(Threshold_for_level_4_level_5_3))
//     Colour setting
#define ParamColour_setting_5_3                  ((knx.paramByte(Colour_setting_5_3) & Colour_setting_5_3Mask) >> Colour_setting_5_3Shift)
// Common pin code
#define ParamCommon_pin_code                     (knx.paramByte(Common_pin_code))
// Common pin code
#define ParamCommon_pin_code_1                   (knx.paramByte(Common_pin_code_1))
// Common pin code
#define ParamCommon_pin_code_2                   (knx.paramByte(Common_pin_code_2))
// Common pin code
#define ParamCommon_pin_code_3                   (knx.paramByte(Common_pin_code_3))
// Language name
#define ParamLanguage_name                       (knx.paramData(Language_name))
#define ParamLanguage_nameStr                    (knx.paramString(Language_name, Language_nameLength))
// Input 1
#define ParamInput_1                             (knx.paramByte(Input_1) & Input_1Mask)
// Display function
#define ParamDisplay_function                    (knx.paramByte(Display_function))
// Function description (max 18char.)
#define ParamFunction_description_max_18char     (knx.paramData(Function_description_max_18char))
#define ParamFunction_description_max_18charStr  (knx.paramString(Function_description_max_18char, Function_description_max_18charLength))
// Time period for request external sensor [0..255]
#define ParamTime_period_for_request_external_sensor_0_255_min (knx.paramByte(Time_period_for_request_external_sensor_0_255_min))
// Temperature display units
#define ParamTemperature_display_units_2         (knx.paramByte(Temperature_display_units_2))
// Status text for no rain (0-OFF)
#define ParamStatus_text_for_no_rain_0_OFF       (knx.paramData(Status_text_for_no_rain_0_OFF))
#define ParamStatus_text_for_no_rain_0_OFFStr    (knx.paramString(Status_text_for_no_rain_0_OFF, Status_text_for_no_rain_0_OFFLength))
// Associated function 1
#define ParamAssociated_function_1               (knx.paramByte(Associated_function_1))
// Associated function 2
#define ParamAssociated_function_2               (knx.paramByte(Associated_function_2))
// Associated function 3
#define ParamAssociated_function_3               (knx.paramByte(Associated_function_3))
// Associated function 4
#define ParamAssociated_function_4               (knx.paramByte(Associated_function_4))
//     Output value
#define ParamOutput_value_1                      (knx.paramByte(Output_value_1))
//     Output value
#define ParamOutput_value_3                      (knx.paramByte(Output_value_3))
//     Output value
#define ParamOutput_value                        (knx.paramByte(Output_value))
//     Output value
#define ParamOutput_value_2                      (knx.paramByte(Output_value_2))
// Object datatype of display brightness
#define ParamObject_datatype_of_display_brightness ((knx.paramByte(Object_datatype_of_display_brightness) & Object_datatype_of_display_brightnessMask) >> Object_datatype_of_display_brightnessShift)
// Object datatype of display CO2
#define ParamObject_datatype_of_display_CO2      ((knx.paramByte(Object_datatype_of_display_CO2) & Object_datatype_of_display_CO2Mask) >> Object_datatype_of_display_CO2Shift)
// Object datatype of display VOC
#define ParamObject_datatype_of_display_VOC      ((knx.paramByte(Object_datatype_of_display_VOC) & Object_datatype_of_display_VOCMask) >> Object_datatype_of_display_VOCShift)
// Object datatype of display wind speed
#define ParamObject_datatype_of_display_wind_speed ((knx.paramByte(Object_datatype_of_display_wind_speed) & Object_datatype_of_display_wind_speedMask) >> Object_datatype_of_display_wind_speedShift)
// Object datatype of display PM2.5
#define ParamObject_datatype_of_display_PM2_5    ((knx.paramByte(Object_datatype_of_display_PM2_5) & Object_datatype_of_display_PM2_5Mask) >> Object_datatype_of_display_PM2_5Shift)
// Text for unit
#define ParamText_for_unit                       (knx.paramData(Text_for_unit))
#define ParamText_for_unitStr                    (knx.paramString(Text_for_unit, Text_for_unitLength))
// Status text for rain (1-ON)
#define ParamStatus_text_for_rain_1_ON           (knx.paramData(Status_text_for_rain_1_ON))
#define ParamStatus_text_for_rain_1_ONStr        (knx.paramString(Status_text_for_rain_1_ON, Status_text_for_rain_1_ONLength))
// Text for unit
#define ParamText_for_unit_Voc_co2               (knx.paramData(Text_for_unit_Voc_co2))
#define ParamText_for_unit_Voc_co2Str            (knx.paramString(Text_for_unit_Voc_co2, Text_for_unit_Voc_co2Length))
//     Time
#define ParamTime_1_2                            (knx.paramByte(Time_1_2))
//     Time
#define ParamTime                                (knx.paramByte(Time))
//     Time
#define ParamTime_11                             (knx.paramByte(Time_11))
//     Time
#define ParamTime_1_3                            (knx.paramByte(Time_1_3))
//     Time
#define ParamTime_12                             (knx.paramByte(Time_12))
//     Time
#define ParamTime_1_4                            (knx.paramByte(Time_1_4))
//     Time
#define ParamTime_13                             (knx.paramByte(Time_13))
//     Time
#define ParamTime_1_5                            (knx.paramByte(Time_1_5))
//     Time
#define ParamTime_1_6                            (knx.paramByte(Time_1_6))
//     Time
#define ParamTime_14                             (knx.paramByte(Time_14))
//     Time
#define ParamTime_15                             (knx.paramByte(Time_15))
//     Time
#define ParamTime_1_7                            (knx.paramByte(Time_1_7))
//     Time
#define ParamTime_16                             (knx.paramByte(Time_16))
//     Time
#define ParamTime_1_8                            (knx.paramByte(Time_1_8))
//     Time
#define ParamTime_17                             (knx.paramByte(Time_17))
//     Time
#define ParamTime_1_9                            (knx.paramByte(Time_1_9))
//     Time
#define ParamTime_18                             (knx.paramByte(Time_18))
//     Time
#define ParamTime_1_10                           (knx.paramByte(Time_1_10))
//     Time
#define ParamTime_1_11                           (knx.paramByte(Time_1_11))
//     Time
#define ParamTime_19                             (knx.paramByte(Time_19))
// Input 2
#define ParamInput_2                             (knx.paramByte(Input_2) & Input_2Mask)
// Input 3
#define ParamInput_3                             (knx.paramByte(Input_3) & Input_3Mask)
// Input 4
#define ParamInput_4                             (knx.paramByte(Input_4) & Input_4Mask)
// Input interface
#define ParamInput_interface                     (knx.paramByte(Input_interface) & Input_interfaceMask)
// Humidity calibration
#define ParamHumidity_calibration                (knx.paramByte(Humidity_calibration))
// Send humidity when the result change by [0..20]
#define ParamSend_humidity_when_the_result_change_by_0_20 (knx.paramByte(Send_humidity_when_the_result_change_by_0_20))
// Cyclically send humidity [0..255,0=inactive]
#define ParamCyclically_send_humidity_0_255_0_inactive (knx.paramByte(Cyclically_send_humidity_0_255_0_inactive))
//     Threshold value for low humidity alarm [5..20]
#define ParamThreshold_value_for_low_humidity_alarm_5_20 (knx.paramByte(Threshold_value_for_low_humidity_alarm_5_20))
//     Threshold value for high humidity alarm [70..85]
#define ParamThreshold_value_for_high_humidity_alarm_70_85 (knx.paramByte(Threshold_value_for_high_humidity_alarm_70_85))
// Send alarm telegram for low/high humidity
#define ParamSend_alarm_telegram_for_low_high_humidity (knx.paramByte(Send_alarm_telegram_for_low_high_humidity) & Send_alarm_telegram_for_low_high_humidityMask)
// Voice reminder function
#define ParamVoice_reminder_function             ((knx.paramByte(Voice_reminder_function) & Voice_reminder_functionMask) >> Voice_reminder_functionShift)
// Number of voice reminders (Max. 8)
#define ParamNumber_of_voice_reminders_Max_8     (knx.paramByte(Number_of_voice_reminders_Max_8))
// Display function
#define ParamDisplay_function_2                  (knx.paramByte(Display_function_2))
// Function description (max 18char.)
#define ParamFunction_description_max_18char_2   (knx.paramData(Function_description_max_18char_2))
#define ParamFunction_description_max_18char_2Str (knx.paramString(Function_description_max_18char_2, Function_description_max_18char_2Length))
// Time period for request external sensor [0..255]
#define ParamTime_period_for_request_external_sensor_0_255_min_2 (knx.paramByte(Time_period_for_request_external_sensor_0_255_min_2))
// Temperature display units
#define ParamTemperature_display_units_3         (knx.paramByte(Temperature_display_units_3))
// Status text for no rain (0-OFF)
#define ParamStatus_text_for_no_rain_0_OFF_2     (knx.paramData(Status_text_for_no_rain_0_OFF_2))
#define ParamStatus_text_for_no_rain_0_OFF_2Str  (knx.paramString(Status_text_for_no_rain_0_OFF_2, Status_text_for_no_rain_0_OFF_2Length))
// Text for unit
#define ParamText_for_unit_2                     (knx.paramData(Text_for_unit_2))
#define ParamText_for_unit_2Str                  (knx.paramString(Text_for_unit_2, Text_for_unit_2Length))
// Status text for rain (1-ON)
#define ParamStatus_text_for_rain_1_ON_2         (knx.paramData(Status_text_for_rain_1_ON_2))
#define ParamStatus_text_for_rain_1_ON_2Str      (knx.paramString(Status_text_for_rain_1_ON_2, Status_text_for_rain_1_ON_2Length))
// Text for unit
#define ParamText_for_unit_Voc_co2_2             (knx.paramData(Text_for_unit_Voc_co2_2))
#define ParamText_for_unit_Voc_co2_2Str          (knx.paramString(Text_for_unit_Voc_co2_2, Text_for_unit_Voc_co2_2Length))
// Object datatype of display VOC
#define ParamObject_datatype_of_display_VOC_2    ((knx.paramByte(Object_datatype_of_display_VOC_2) & Object_datatype_of_display_VOC_2Mask) >> Object_datatype_of_display_VOC_2Shift)
// Object datatype of display CO2
#define ParamObject_datatype_of_display_CO2_2    ((knx.paramByte(Object_datatype_of_display_CO2_2) & Object_datatype_of_display_CO2_2Mask) >> Object_datatype_of_display_CO2_2Shift)
// Object datatype of display brightness
#define ParamObject_datatype_of_display_brightness_2 ((knx.paramByte(Object_datatype_of_display_brightness_2) & Object_datatype_of_display_brightness_2Mask) >> Object_datatype_of_display_brightness_2Shift)
// Object datatype of display wind speed
#define ParamObject_datatype_of_display_wind_speed_2 ((knx.paramByte(Object_datatype_of_display_wind_speed_2) & Object_datatype_of_display_wind_speed_2Mask) >> Object_datatype_of_display_wind_speed_2Shift)
// Object datatype of display PM2.5
#define ParamObject_datatype_of_display_PM2_5_2  ((knx.paramByte(Object_datatype_of_display_PM2_5_2) & Object_datatype_of_display_PM2_5_2Mask) >> Object_datatype_of_display_PM2_5_2Shift)
// AI model service provider
#define ParamLLM_service_provider                (knx.paramByte(LLM_service_provider))
// AI model API Key
#define ParamLLM_api_key                         (knx.paramData(LLM_api_key))
#define ParamLLM_api_keyStr                      (knx.paramString(LLM_api_key, LLM_api_keyLength))
// AI model name (empty = provider default)
#define ParamLLM_model_name                      (knx.paramData(LLM_model_name))
#define ParamLLM_model_nameStr                   (knx.paramString(LLM_model_name, LLM_model_nameLength))
// AI model API base URL (empty = provider default)
#define ParamLLM_base_url                        (knx.paramData(LLM_base_url))
#define ParamLLM_base_urlStr                     (knx.paramString(LLM_base_url, LLM_base_urlLength))
// Voice assistant (ESP-SR wake word + local commands)
#define ParamVoice_assistant_enable              (knx.paramByte(Voice_assistant_enable))
// ASR / TTS API Key (empty = AI model API Key)
#define ParamVoice_api_key                       (knx.paramData(Voice_api_key))
#define ParamVoice_api_keyStr                    (knx.paramString(Voice_api_key, Voice_api_keyLength))
// ASR endpoint URL (empty = AI model base URL + /audio/transcriptions)
#define ParamVoice_asr_url                       (knx.paramData(Voice_asr_url))
#define ParamVoice_asr_urlStr                    (knx.paramString(Voice_asr_url, Voice_asr_urlLength))
// ASR model (empty = whisper-1)
#define ParamVoice_asr_model                     (knx.paramData(Voice_asr_model))
#define ParamVoice_asr_modelStr                  (knx.paramString(Voice_asr_model, Voice_asr_modelLength))
// TTS endpoint URL (empty = AI model base URL + /audio/speech)
#define ParamVoice_tts_url                       (knx.paramData(Voice_tts_url))
#define ParamVoice_tts_urlStr                    (knx.paramString(Voice_tts_url, Voice_tts_urlLength))
// TTS model (empty = tts-1)
#define ParamVoice_tts_model                     (knx.paramData(Voice_tts_model))
#define ParamVoice_tts_modelStr                  (knx.paramString(Voice_tts_model, Voice_tts_modelLength))
// TTS voice (empty = alloy)
#define ParamVoice_tts_voice                     (knx.paramData(Voice_tts_voice))
#define ParamVoice_tts_voiceStr                  (knx.paramString(Voice_tts_voice, Voice_tts_voiceLength))

// Communication objects with single occurrence
#define KoIn_operation 1
#define KoDate 2
#define KoTime_21 3
#define KoScreen_brightness 4
#define KoTemperature_value 5
#define KoLow_temperature_alarm 6
#define KoScreen_on_off 1987
#define KoScreen_locking 1986
#define KoNight_mode_2 1991
#define KoSummer_time_status 1992
#define KoDis_En_Proximity_function 1993
#define KoProximity_input 1994
#define KoProximity_output 1995
#define KoSwitch_control 388
#define KoBrightness_control_value 389
#define KoColour_temperature_control_value 390
#define KoWarm_white_brightness_control_value 391
#define KoCool_white_brightness_control_value 392
#define KoHigh_temperature_alarm 7
#define KoMain_scene_trigger 83
#define KoStart_HCL 382
#define KoHCL_status 383
#define KoBrightness_value_3 384
#define KoColour_temperature_value 385
#define KoWarm_white_brightness 386
#define KoCool_white_brightness 387
#define KoDevice_online_common_1_status 433
#define KoDevice_online_common_2_status 434
#define KoDevice_online_common_3_status 435
#define KoDevice_online_common_4_status 436
#define KoDevice_online_common_5_status 437
#define KoDevice_online_common_6_status 438
#define KoDevice_online_common_7_status 439
#define KoDevice_online_common_8_status 440
#define KoDevice_online_common_9_status 441
#define KoDevice_online_common_10_status 442
#define KoExt_temperature_value 1996
#define KoHumidity_value 8
#define KoLow_humidity_alarm 9
#define KoHigh_humidity_alarm 10
#define KoExt_temperature_value_2 1997

// General
#define KoIn_operation                        (knx.getGroupObject(KoIn_operation))
// General
#define KoDate                                (knx.getGroupObject(KoDate))
// General
#define KoTime_21                             (knx.getGroupObject(KoTime_21))
// General
#define KoScreen_brightness                   (knx.getGroupObject(KoScreen_brightness))
// Internal sensor
#define KoTemperature_value                   (knx.getGroupObject(KoTemperature_value))
// Internal sensor
#define KoLow_temperature_alarm               (knx.getGroupObject(KoLow_temperature_alarm))
// Extension function
#define KoScreen_on_off                       (knx.getGroupObject(KoScreen_on_off))
// Extension function
#define KoScreen_locking                      (knx.getGroupObject(KoScreen_locking))
// Extension function
#define KoNight_mode_2                        (knx.getGroupObject(KoNight_mode_2))
// Extension function
#define KoSummer_time_status                  (knx.getGroupObject(KoSummer_time_status))
// Extension function
#define KoDis_En_Proximity_function           (knx.getGroupObject(KoDis_En_Proximity_function))
// Extension function
#define KoProximity_input                     (knx.getGroupObject(KoProximity_input))
// Extension function
#define KoProximity_output                    (knx.getGroupObject(KoProximity_output))
// Human Centric Lighting(HCL)
#define KoSwitch_control                      (knx.getGroupObject(KoSwitch_control))
// Human Centric Lighting(HCL)
#define KoBrightness_control_value            (knx.getGroupObject(KoBrightness_control_value))
// Human Centric Lighting(HCL)
#define KoColour_temperature_control_value    (knx.getGroupObject(KoColour_temperature_control_value))
// Human Centric Lighting(HCL)
#define KoWarm_white_brightness_control_value (knx.getGroupObject(KoWarm_white_brightness_control_value))
// Human Centric Lighting(HCL)
#define KoCool_white_brightness_control_value (knx.getGroupObject(KoCool_white_brightness_control_value))
// Internal sensor
#define KoHigh_temperature_alarm              (knx.getGroupObject(KoHigh_temperature_alarm))
// Scene Group
#define KoMain_scene_trigger                  (knx.getGroupObject(KoMain_scene_trigger))
// Human Centric Lighting(HCL)
#define KoStart_HCL                           (knx.getGroupObject(KoStart_HCL))
// Human Centric Lighting(HCL)
#define KoHCL_status                          (knx.getGroupObject(KoHCL_status))
// Human Centric Lighting(HCL)
#define KoBrightness_value_3                  (knx.getGroupObject(KoBrightness_value_3))
// Human Centric Lighting(HCL)
#define KoColour_temperature_value            (knx.getGroupObject(KoColour_temperature_value))
// Human Centric Lighting(HCL)
#define KoWarm_white_brightness               (knx.getGroupObject(KoWarm_white_brightness))
// Human Centric Lighting(HCL)
#define KoCool_white_brightness               (knx.getGroupObject(KoCool_white_brightness))
// KNX Channel general
#define KoDevice_online_common_1_status       (knx.getGroupObject(KoDevice_online_common_1_status))
// KNX Channel general
#define KoDevice_online_common_2_status       (knx.getGroupObject(KoDevice_online_common_2_status))
// KNX Channel general
#define KoDevice_online_common_3_status       (knx.getGroupObject(KoDevice_online_common_3_status))
// KNX Channel general
#define KoDevice_online_common_4_status       (knx.getGroupObject(KoDevice_online_common_4_status))
// KNX Channel general
#define KoDevice_online_common_5_status       (knx.getGroupObject(KoDevice_online_common_5_status))
// KNX Channel general
#define KoDevice_online_common_6_status       (knx.getGroupObject(KoDevice_online_common_6_status))
// KNX Channel general
#define KoDevice_online_common_7_status       (knx.getGroupObject(KoDevice_online_common_7_status))
// KNX Channel general
#define KoDevice_online_common_8_status       (knx.getGroupObject(KoDevice_online_common_8_status))
// KNX Channel general
#define KoDevice_online_common_9_status       (knx.getGroupObject(KoDevice_online_common_9_status))
// KNX Channel general
#define KoDevice_online_common_10_status      (knx.getGroupObject(KoDevice_online_common_10_status))
// Home - Item 1
#define KoExt_temperature_value               (knx.getGroupObject(KoExt_temperature_value))
// Internal sensor
#define KoHumidity_value                      (knx.getGroupObject(KoHumidity_value))
// Internal sensor
#define KoLow_humidity_alarm                  (knx.getGroupObject(KoLow_humidity_alarm))
// Internal sensor
#define KoHigh_humidity_alarm                 (knx.getGroupObject(KoHigh_humidity_alarm))
// Home - Item 2
#define KoExt_temperature_value_2             (knx.getGroupObject(KoExt_temperature_value_2))


// enumeration types


#ifdef MAIN_FirmwareRevision
#ifndef FIRMWARE_REVISION
#define FIRMWARE_REVISION MAIN_FirmwareRevision
#endif
#endif
#ifdef MAIN_FirmwareName
#ifndef FIRMWARE_NAME
#define FIRMWARE_NAME MAIN_FirmwareName
#endif
#endif
