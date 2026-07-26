#include <avr/power.h>
#include <avr/sleep.h>
#include <avr/wdt.h>
#include <RadioLib.h>
#include <SPI.h>
#include <Wire.h>
#include <AHTxx.h>

// Node id, transmitted in every packet. Must match a node_id in the gateway's
// packages: block. Decimal, no leading zeros (0-65535).
const uint16_t NODE_ID = -1;

// Each sleep cycle is ~8s. 450 cycles ~ 1 hour.
#define SLEEP_CYCLE      450

#define FREQUENCY        868.0
#define BANDWIDTH        125.0
#define SPREADING_FACTOR 9
#define CODING_RATE      7
#define OUTPUT_POWER     10
#define PREAMBLE_LEN     8
#define GAIN             0

// 328p
#define DIO0             2
#define DIO1             6
#define LORA_RST         4
#define LORA_CS          10

// pin set
#define PWM_OUT_PIN      9
#define SENSOR_POWER_PIN 5
#define ADC_PIN          A2
#define VOLTAGE_PIN      A3

// Moisture calibration at nominal 3.0V supply (2x AAA)
#define MOISTURE_DRY     884
#define MOISTURE_WET     560

SX1276 radio = new Module(LORA_CS, DIO0, LORA_RST, DIO1);
AHTxx aht10(AHTXX_ADDRESS_X38, AHT1x_SENSOR);

volatile int count = 0;
int sensorValue    = 0;
int batValue       = 0;
float temperature  = 0.0;
float humidity     = 0.0;

void setup() {
  MCUSR = 0;
  wdt_disable();
  power_usart0_disable();
  power_timer2_disable();
  delay(100);

  pinMode(SENSOR_POWER_PIN, OUTPUT);
  pinMode(LORA_RST, OUTPUT);
  digitalWrite(LORA_RST, HIGH);

  radio.begin(FREQUENCY, BANDWIDTH, SPREADING_FACTOR, CODING_RATE,
              RADIOLIB_SX127X_SYNC_WORD, OUTPUT_POWER, PREAMBLE_LEN, GAIN);

  do_stuff();
}

void loop() {
  wdt_disable();

  if (count > SLEEP_CYCLE) {
    do_stuff();
    count = 0;
  }

  power_down();
  enter_sleep();
}

void do_stuff() {
  power_up();

  // A3 (battery divider) and A2 (moisture) both hang off the switched VCC rail
  // gated by SENSOR_POWER_PIN, so keep it powered across all three reads.
  digitalWrite(SENSOR_POWER_PIN, HIGH);
  delay(100);
  read_temperature_humidity();
  read_moisture();
  read_battery();
  digitalWrite(SENSOR_POWER_PIN, LOW);

  send_message();
  delay(1000);
  radio.sleep();
}

ISR(WDT_vect) {
  count++;
}

void power_up() {
  pinMode(PWM_OUT_PIN, OUTPUT);
  TCCR1A = bit(COM1A0);
  TCCR1B = bit(WGM12) | bit(CS10);
  OCR1A  = 1;  // 2MHz PWM for capacitive moisture excitation
  delay(100);
}

void power_down() {
  pinMode(PWM_OUT_PIN, INPUT);
  TWCR &= ~(bit(TWEN) | bit(TWIE) | bit(TWEA));
  digitalWrite(A4, LOW);
  digitalWrite(A5, LOW);
  delay(50);
}

void enter_sleep() {
  ADCSRA = 0;
  set_sleep_mode(SLEEP_MODE_PWR_DOWN);

  MCUSR  = 0;
  WDTCSR = bit(WDCE) | bit(WDE);
  WDTCSR = bit(WDIE) | bit(WDP3) | bit(WDP0);  // interrupt mode, 8s timeout
  wdt_reset();

  noInterrupts();
  sleep_enable();
  MCUCR = bit(BODS) | bit(BODSE);
  MCUCR = bit(BODS);
  interrupts();
  sleep_cpu();
  sleep_disable();
}

void read_temperature_humidity() {
  Wire.begin();

  int retries = 0;
  while (!aht10.begin() && retries < 3) {
    delay(1000);
    retries++;
  }

  float t = aht10.readTemperature();
  float h = aht10.readHumidity(AHTXX_USE_READ_DATA);

  // Keep last good reading on a comms/CRC failure instead of sending 255.
  if (aht10.getStatus() == AHTXX_NO_ERROR) {
    temperature = t;
    humidity    = h;
  }
}

int read_adc(uint8_t admux) {
  ADMUX  = admux;
  ADCSRA = _BV(ADEN) | _BV(ADPS1) | _BV(ADPS0);
  delay(50);

  long sum = 0;
  for (int i = 0; i < 3; i++) {
    ADCSRA |= _BV(ADSC);
    while (ADCSRA & _BV(ADSC));
    sum += ADC;
    ADCSRA |= _BV(ADIF);
    delay(10);
  }
  return (int)(sum / 3);
}

void read_moisture() {
  // AVCC reference, ADC2
  sensorValue = read_adc(_BV(REFS0) | _BV(MUX1));
}

void read_battery() {
  // Internal 1.1V reference, ADC3
  batValue = read_adc(_BV(REFS1) | _BV(REFS0) | _BV(MUX1) | _BV(MUX0));
}

void send_message() {
  float moisture = constrain(
    (MOISTURE_DRY - sensorValue) / (float)(MOISTURE_DRY - MOISTURE_WET) * 100.0f,
    0.0f, 100.0f);
  // batValue is A3 read against the 1.1V internal reference. A3 sees Vbat
  // through a 1M/470k divider (x470/1470), so scale back up to pack volts.
  // State-of-charge mapping is done on the gateway, not here.
  float battery = batValue * (1.1f / 1023.0f) * (1470.0f / 470.0f);

  // 8-byte little-endian binary packet. Parsed in esphome-dual.yaml on_packet.
  struct __attribute__((packed)) {
    uint16_t id;       // node id
    int16_t  temp_dc;  // temperature, 0.1 C
    uint8_t  hum;      // humidity, %RH
    uint8_t  moi;      // moisture, %
    uint16_t bat_mv;   // battery, millivolts
  } pkt;
  pkt.id      = NODE_ID;
  pkt.temp_dc = (int16_t)lroundf(temperature * 10.0f);
  pkt.hum     = (uint8_t)constrain(lroundf(humidity), 0, 100);
  pkt.moi     = (uint8_t)lroundf(moisture);
  pkt.bat_mv  = (uint16_t)lroundf(battery * 1000.0f);

  radio.transmit((uint8_t*)&pkt, sizeof(pkt));
}
