/*
 * AS7341 Based Colour Picker Panel Light
 * Made by www.wiztaqnia.com
 * Modified date: 30/11/2026
 * Typical pin layout used:
 * --------------------------------------------------------------------------------------------
 * Signal               CJMCU 8x8              AS7341           TTP223B           Arduino    
 *                    RGB LED Driver          Spectral       Capacitive Touch      Nano
 *                   Development Board      Colour Sensor       Switch             Every                                            
 * --------------------------------------------------------------------------------------------
 * 3.3V                     --                  VCC               VCC              3V3      
 * 5V                       5V                  --                --               +5V      
 * GND(Ground)              GND                 GND               GND              GND                
 * DIN (Data Input)         DIN                 --                --               D6      
 * SIG (Signal Out)         --                  --                --               D2
 * SCL (Serial Clock)       --                  SCL               SCL              A4
 * SDA (Serial Data)        --                  SDA               SDA              A5
 */
#include <Wire.h>                 
#include <EEPROM.h>               
#include <Adafruit_AS7341.h>      // AS7341 Spectral Color Sensor driver
#include <Adafruit_NeoPixel.h>    // 64 WS2812B LEDs driver

// ---------- Pin and hardware settings ----------
#define SIG              2        // TTP223B Capacitive Touch Switch's SIG pin
#define DIN              6        // CJMCU 8x8 RGB LED Driver Development Board's data pin 
#define NUM_LEDS         64       // Number of LEDS in the WS2812B number of LEDs in the matrix
#define BOARD_LED_MA     70       // Brightness of AS7341 Spectral Color Sensor's Built in LEDs(mA)

// ---------- Timing settings (in milliseconds) ----------
#define DEBOUNCE_MS      50       // Ignore touch signal changes shorter than this as noise
#define TAP_WINDOW_MS    400      // Taps closer together than this count as one group
#define LOCK_GUARD_MS    2000     // After locking, ignore taps for 2 seconds

// ---------- Color settings ----------
#define MIN_TOTAL_LIGHT  100.0    // Total light below this means, its too dark to read
#define SAT_LEVEL        60000.0  // A band reading above this is saturated (too bright)
#define DARK_OFFSET      5.0      // Baseline noise removed from every band

// ---------- EEPROM settings ----------
#define CAL_MAGIC        0x7A14   // Valid calibration saved address
#define CAL_ADDRESS      0        // Pre-Calibration address 
#define LOCK_MAGIC       0x7A15   // Valid lock saved address
#define LOCK_ADDRESS     32       // Locked data address post calibration


struct CalData {
  uint16_t magic;                 // Must equal CAL_MAGIC to be trusted
  float    calR, calG, calB;      // White-balance factors for red, green, blue
};


struct LockData {
  uint16_t magic;                 // Must equal LOCK_MAGIC
  uint8_t  r, g, b;               // The locked color
  uint8_t  isLocked;              // 1 = the colour was locked when power went off
};

Adafruit_AS7341 color_picker;                                           
Adafruit_NeoPixel matrix(NUM_LEDS, DIN, NEO_GRB + NEO_KHZ800);   //Adafruit_NeoPixel(pixel_count,PWM_pin,pixels are wired for GRB bitstream+800 KHz bitstream)

const as7341_gain_t gain_settings[] = {AS7341_GAIN_64X, AS7341_GAIN_16X, AS7341_GAIN_4X};// gain_settings[]={64x gain: Highest sensitivity, suitable for dark objects,
//16x gain: Balanced sensitivity for general measurements, 4x gain : Lowest sensitivity, suitable for bright objects}
int gainIndex = 1;                                

// ---------- Lock state ----------
bool locked = false;                              // True when a colour is held on the matrix
uint8_t lockedR = 0, lockedG = 0, lockedB = 0;    // The held color
unsigned long lockedAt = 0;                       // When the colour was locked (for the guard time)

// ---------- Touch state ----------
bool lastRaw = LOW;                               // Last raw reading from the touch pin
bool stableState = LOW;                           // Debounced (trusted) touch state
unsigned long lastChangeTime = 0;                 // When the raw reading last changed
int tapCount = 0;                                 // Taps in the current group
unsigned long lastTapTime = 0;                    // Time of the most recent tap

float calR = 1.0, calG = 1.0, calB = 1.0; // 1.0 means no correction. Calibration changes these so white looks neutral.

// Set all LEDs to one color
void solidColor(uint8_t r, uint8_t g, uint8_t b) {
  for (int i = 0; i < NUM_LEDS; i++) {
    matrix.setPixelColor(i, matrix.Color(r, g, b));  
  }
  matrix.show();                                      
}

// Flash the whole matrix a number of times for feedback
void blinkAll(uint8_t r, uint8_t g, uint8_t b, int times, int onMs, int offMs) {
  for (int t = 0; t < times; t++) {
    solidColor(r, g, b);      
    delay(onMs);
    solidColor(0, 0, 0);      
    delay(offMs);
  }
}

// Soft blue breathing light for the idle state.
// It runs without blocking, so the touch pad is still checked on time.
void bluePulse() {
  static unsigned long lastStep = 0;      
  static int level = 5;                   
  static int dir = 1;                     

  if (millis() - lastStep < 30) return;   
  lastStep = millis();

  level += dir;                           
  if (level >= 40) dir = -1;             
  if (level <= 5)  dir = 1;             

  for (int i = 0; i < NUM_LEDS; i++) {
    matrix.setPixelColor(i, matrix.Color(0, 0, level * 5));  // Turn all 64 LEDS of WS2812B 8x8 matrix 'blue'= power on
  }
  matrix.show();
}

void startReading() {
  gainIndex = 1;                         
  color_picker.setGain(gain_settings[gainIndex]);
  color_picker.enableLED(true);                 //Turn ON AS7341 Spectral Color Sensor's Built in LEDs
  delay(50);                              
}


void stopReading() {
  color_picker.enableLED(false);               //Turn OFF AS7341 Spectral Color Sensor's Built in LEDs 
}


bool readRGB(float &r, float &g, float &b) {
  for (int attempt = 0; attempt < 4; attempt++) {   
    if (!color_picker.readAllChannels()) return false;    

    // Read the visible channels 
    float f1 = color_picker.getChannel(AS7341_CHANNEL_415nm_F1);   // violet
    float f2 = color_picker.getChannel(AS7341_CHANNEL_445nm_F2);   // blue
    float f3 = color_picker.getChannel(AS7341_CHANNEL_480nm_F3);   // cyan-blue
    float f4 = color_picker.getChannel(AS7341_CHANNEL_515nm_F4);   // green
    float f5 = color_picker.getChannel(AS7341_CHANNEL_555nm_F5);   // yellow-green
    float f6 = color_picker.getChannel(AS7341_CHANNEL_590nm_F6);   // orange
    float f7 = color_picker.getChannel(AS7341_CHANNEL_630nm_F7);   // red
    float f8 = color_picker.getChannel(AS7341_CHANNEL_680nm_F8);   // deep red

    // Find the brightest band to check for saturation
    float peak = max(max(max(f1, f2), max(f3, f4)), max(max(f5, f6), max(f7, f8)));
    if (peak > SAT_LEVEL) {
      if (gainIndex < 2) {                
        gainIndex++;
        color_picker.setGain(gain_settings[gainIndex]); // Lower gain, then retry
        continue;
      }
      return false;                       
    }

    // Group the bands into red, green, and blue as per weighted averages 
    b = (0.45 * f1) + (0.35 * f2) + (0.20 * f3);
    g = (0.40 * f4) + (0.60 * f5);
    r = (0.55 * f7) + (0.45 * f8);

    // Remove the sensor's baseline noise so dark colors don't look tinted
    b = max(0.0f, b - DARK_OFFSET);
    g = max(0.0f, g - DARK_OFFSET);
    r = max(0.0f, r - DARK_OFFSET);

    // Apply the white-balance correction from calibration
    r *= calR;
    g *= calG;
    b *= calB;
    return true;
  }
  return false;                          
}

// Turn one reading into a displayable RGB color (0 to 255 per channel)
bool scanColor(uint8_t &outR, uint8_t &outG, uint8_t &outB) {
  float r, g, b;
  if (!readRGB(r, g, b)) return false;          // Return false if no usable reading

  float total = r + g + b;
  if (total < MIN_TOTAL_LIGHT) return false;   // Return false if too dark to trust

  // Divide by the total so only the color balance remains, not the brightness
  r /= total;
  g /= total;
  b /= total;

  // Boost saturation: push each channel away from the average.
  // This undoes the washed-out look from the broad sensor filters.
  float mean = (r + g + b) / 3.0;
  r = mean + (r - mean) * 1.35;
  g = mean + (g - mean) * 1.35;
  b = mean + (b - mean) * 1.35;

  // Keep the values in range 0 to 1
  r = constrain(r, 0.0, 1.0);
  g = constrain(g, 0.0, 1.0);
  b = constrain(b, 0.0, 1.0);

  // Scale so the strongest channel is exactly 1.0 (the color looks vivid)
  float m = max(r, max(g, b));
  if (m > 0.0) {
    r /= m;
    g /= m;
    b /= m;
  }

  // Gamma correction: makes the LED brightness look right to the eye
  float gamma = 1.0 / 2.2;
  outR = (uint8_t)(pow(r, gamma) * 255.0 + 0.5);
  outG = (uint8_t)(pow(g, gamma) * 255.0 + 0.5);
  outB = (uint8_t)(pow(b, gamma) * 255.0 + 0.5);
  return true;
}

// Save the white-balance factors so they survive power-off
void saveCalibration() {
  CalData d;
  d.magic = CAL_MAGIC;                   
  d.calR = calR;
  d.calG = calG;
  d.calB = calB;
  EEPROM.put(CAL_ADDRESS, d);             
}

// Load the saved factors at startup. If nothing valid is saved, keep 1.0.
void loadCalibration() {
  CalData d;
  EEPROM.get(CAL_ADDRESS, d);             
  if (d.magic != CAL_MAGIC) return;       
  if (d.calR <= 0 || d.calG <= 0 || d.calB <= 0) return;  
  calR = d.calR;
  calG = d.calG;
  calB = d.calB;
}

// Save the lock so the AS7341 Based Color Picker Panel Light comes back on the same color after power-off
void saveLock() {
  LockData d;
  d.magic = LOCK_MAGIC;                  
  d.r = lockedR;
  d.g = lockedG;
  d.b = lockedB;
  d.isLocked = locked ? 1 : 0;            
  EEPROM.put(LOCK_ADDRESS, d);
}

// At power-up, restore the last locked color if there was one
void loadLock() {
  LockData d;
  EEPROM.get(LOCK_ADDRESS, d);
  if (d.magic != LOCK_MAGIC || d.isLocked != 1) return;  
  lockedR = d.r;
  lockedG = d.g;
  lockedB = d.b;
  locked = true;
  lockedAt = millis() - LOCK_GUARD_MS;    // Guard time is already over, so a tap unlocks at once
}

// Single tap: scan the object and hold its color until the next tap
void scanAndLock() {
  startReading();                         // Initialise the scan
  blinkAll(255, 200, 0, 3, 100, 100);     // Blink all 64 LEDS of WS2812B 8x8 matrix 'yellow'= scanning state

  uint8_t r, g, b;
  bool ok = scanColor(r, g, b);           
  stopReading();                          // Turn ON AS7341 Spectral Color Sensor's Built in LEDs

  if (ok) {
    lockedR = r;                          
    lockedG = g;
    lockedB = b;
    locked = true;
    lockedAt = millis();                  
    saveLock();                           
    solidColor(lockedR, lockedG, lockedB);
  } else {
    blinkAll(255, 0, 0, 3, 120, 100);     // Blink all 64 LEDS of WS2812B 8x8 matrix 'red' = failed to read
    locked = false;
  }
}

// Tap after the guard time while locked and release the color
void unlock() {
  locked = false;
  saveLock();                             
  solidColor(0, 0, 0);                    
}

// Triple tap: measure a white card and store the correction
void calibrateWhite() {
  float r, g, b;
  if (!readRGB(r, g, b)) {
    blinkAll(255, 0, 0, 3, 120, 100);     // Blink all 64 LEDS of WS2812B 8x8 matrix 'red' = failed to read
    return;
  }

  float avg = (r + g + b) / 3.0;
  if (avg < 1.0) {                        // Blink all 64 LEDS of WS2812B 8x8 matrix 'red' = failed to read
    blinkAll(255, 0, 0, 3, 120, 100);
    return;
  }

  // Each factor scales its channel so all three match the average.
  // A white card then reads as neutral white.
  calR = avg / r;
  calG = avg / g;
  calB = avg / b;

  saveCalibration();                      
  blinkAll(255, 255, 255, 3, 150, 100);   // Blink thrice all 64 LEDS of WS2812B 8x8 matrix 'White' = save calibration
  locked = false;                        
}

// Decide what to do after the tap window closes
void handleTaps(int count) {
  if (count >= 3) {
    startReading();                       // Turn ON AS7341 Spectral Color Sensor's Built in LEDs
    calibrateWhite();                     
    stopReading();
    saveLock();                           // Calibration may clear the lock, so save that
    if (locked) solidColor(lockedR, lockedG, lockedB);   // Calibration failed: show the held color again
  } else if (locked) {
    // Ignore taps during the guard time so an accidental touch doesn't unlock
    if (millis() - lockedAt >= LOCK_GUARD_MS) {
      unlock();                           // Tap after the guard time means unlock
    }
  } else {
    scanAndLock();                        // Single tap means scan and lock
  }
}

void setup() {
  pinMode(SIG, INPUT);                    // TTP223B Capacitive Touch Switch's SIG pin, HIGH while Touch pad is touched
  Wire.begin();                           // Initialise I2C communication 

  matrix.begin();                         // Initiate the CJMCU 8x8 RGB LED Driver Development Board
  matrix.setBrightness(30);               // Set the brightness of the pixels. The range of brightness for each WS2812B pixel is 0 to 255.
  solidColor(0, 0, 0);                    // Turn OFF all 64 LEDS of WS2812B 8x8 matrix 

  if (!color_picker.begin()) {            // Initiate I2C communication with AS7341 Spectral Color Sensor (Slave address of  AS7341 Spectral Color Sensor is 0x39 )
    while (1) {
      blinkAll(255, 0, 0, 1, 150, 150);   // Blink all 64 LEDS of WS2812B 8x8 matrix 'red' = failed to read
    }
  }

  color_picker.setLEDCurrent(BOARD_LED_MA);     // Set the Brightness of AS7341 Spectral Color Sensor's Built in LEDs(mA). The operating current range for both leds combined is 20mA to 70mA.
  color_picker.enableLED(false);                // Turn OFF AS7341 Spectral Color Sensor's Built in LEDs

  color_picker.setATIME(20);                    // Integration time as to how long to look
  color_picker.setASTEP(599);                   // Step size to fine-tune the integration time
  color_picker.setGain(gain_settings[gainIndex]);       // Initialise the gain. Higher gain reads dark objects better; lower gain avoids saturation.

  loadCalibration();                      // Restore saved white balance, if any
  loadLock();                             // Restore the last locked color, if any
  if (locked) solidColor(lockedR, lockedG, lockedB);   
}

void loop() {
  // --- Step 1: debounce the touch pad ---
  bool raw = digitalRead(SIG);      
  if (raw != lastRaw) {                   
    lastChangeTime = millis();            
    lastRaw = raw;
  }

  // Accept the change only if it stayed steady for DEBOUNCE_MS
  if ((millis() - lastChangeTime) > DEBOUNCE_MS && raw != stableState) {
    stableState = raw;
    if (stableState == HIGH) {            
      tapCount++;                      
      lastTapTime = millis();
    }
  }

  // --- Step 2: when the tap window has closed, act on the count ---
  if (tapCount > 0 && (millis() - lastTapTime) > TAP_WINDOW_MS) {
    int count = tapCount;
    tapCount = 0;                        
    handleTaps(count);
  }

  // --- Step 3: display breathe blue while idle (not locked, no taps pending) ---
  if (!locked && tapCount == 0) {
    bluePulse();
  }
}

