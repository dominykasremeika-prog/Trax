#pragma once

#if defined(TARGET_BLUEPILL)
    #define DPIN_LED        PC13
    #define LED_INVERTED    1
    #define APIN_VBAT       A0
    #define USART_INPUT     USART2  // UART2 RX=PA3 TX=PA2
    #define OUTPUT_PIN_MAP  PB_3, PA_8, PA_15 // throttle, aux servo (knife/flip arm), steering servo
    // Armed-trigger output, see trigger.cpp. Only defined for this target --
    // CC3D's OUTPUT_PIN_MAP below already uses PB_5 for a servo channel, so
    // the trigger feature must not be enabled there without picking a
    // different, genuinely free pin first.
    #define DPIN_TRIGGER    PB5

#elif defined(TARGET_CC3D)
    #define DPIN_LED        PB_3
    #define LED_INVERTED    1
    #define APIN_VBAT       PA_14
    #define USART_INPUT     USART3  // UART3 RX=PA11 TX=PA10 -CC3D Flexi port
    #define OUTPUT_PIN_MAP  PB_9, PB_8, PB_7, PA_8, PB_4, PA_2, PB_6, PB_5 // timers: TIM4_CH4,TIM4_CH3,TIM4_CH2,TIM1_CH1,IM3_CH1,TIM2_CH3,TIM4_CH1,TIM3_CH2

#elif defined(TARGET_PURPLEPILL)  // CJMCU1038 Board https://stm32-base.org/boards/STM32F103C8T6-Purple-Pill.html
    #define DPIN_LED        PB_11
    #define LED_INVERTED    1
    #define APIN_VBAT       PA_4  // PA_4=CS
    #define USART_INPUT     USART1  // UART1 RX=PA10 TX=PA9
    #define OUTPUT_PIN_MAP  PA_3, PA_2, PA_1, PA_0, PB_0, PB_1, PA_6, PA_7 // TIM2 CH1-4, TIM3CH1-4  PA_6=MIO PA_7=MOS

#endif

#if !defined(LED_INVERTED)
    #define LED_INVERTED    0
#endif

// The VBAT resistor divider is not defined here: VBAT_R1/VBAT_R2 are in
// config.h (section 10) with the rest of the battery telemetry settings.
// They must not be #defines -- config.h declares them as constexpr, and a
// macro of the same name would substitute into that declaration.
