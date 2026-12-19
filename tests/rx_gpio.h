#pragma once

class String;
enum { LOW, HIGH, INPUT, INPUT_PULLUP, OUTPUT };
void pinMode(int pin, int mode);
int digitalRead(int pin);
void digitalWrite(int pin, int level);

#define GPIO_PIN_BUTTON 1
#define GPIO_PIN_BUTTON2 2
#define GPIO_PIN_LED_RED 3
#define GPIO_PIN_LED_GREEN 4
#define GPIO_PIN_LED_BLUE 5
#define GPIO_LED_RED_INVERTED false
#define GPIO_LED_GREEN_INVERTED false
#define GPIO_LED_BLUE_INVERTED false
