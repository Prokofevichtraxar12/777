#include "rxtx_common.h"

#include "autotune.h"
#include "SessionLink.h"
#include "AirCrypto.h"
#include "AirSecret.h"
#include "relay.h"
#include "txpower.h"
#include "CRSFHandset.h"
#include "CRSFParameters.h"
#include "dynpower.h"
#include "msp.h"
#include "msptypes.h"
#include "stubborn_receiver.h"
#include "stubborn_sender.h"

#include "devHandset.h"
#include "devADC.h"
#include "devLED.h"
#include "devTXLUA.h"
#include "devWIFI.h"
#include "devButton.h"
#include "devVTX.h"
#if defined(PLATFORM_ESP32)
#include "devScreen.h"
#include "devBLE.h"
#include "devGsensor.h"
#include "devThermal.h"
#include "devPDET.h"
#include "devBackpack.h"
#else
// Fake functions for 8285
void checkBackpackUpdate() {}
void sendCRSFTelemetryToBackpack(uint8_t *) {}
void sendMAVLinkTelemetryToBackpack(uint8_t *) {}
#endif

#include "CRSFParser.h"
#include "CRSFRouter.h"
#include "MAVLink.h"
#include "TXModuleEndpoint.h"
#include "TXOTAConnector.h"
#include "TXUSBConnector.h"
#if defined(ZARNITSA_SLOW_LINK)
#if defined(PLATFORM_ESP32)
#include <esp_timer.h>
#endif
#include "zarnitsa_stats.h"
#include "zarnitsa_trace.h"
Zarnitsa::Trace Zarnitsa::trace;
#if defined(ZN_SNAPSHOT)
#include "zarnitsa_snapshot.h"
static_assert(RATE_ZARNITSA_24HZ == Zarnitsa::snapshotFirstRate &&
              RATE_ZARNITSA_3HZ == Zarnitsa::snapshotFirstRate + Zarnitsa::rateCount - 1,
              "Check Snapshot SYNC layout");
#endif
#endif

#if defined(PLATFORM_ESP8266)
#include <user_interface.h>
#endif

/// define some libs to use ///
MSP msp;
ELRS_EEPROM eeprom;
TxConfig config;
Stream *TxUSB;

// Variables / constants for Airport //
FIFO<AP_MAX_BUF_LEN> apInputBuffer;
FIFO<AP_MAX_BUF_LEN> apOutputBuffer;

#define UART_INPUT_BUF_LEN 1024
FIFO<UART_INPUT_BUF_LEN> uartInputBuffer;

uint8_t mavlinkSSBuffer[CRSF_MAX_PACKET_LEN]; // Buffer for current stubbon sender packet (mavlink only)

extern bool webserverPreventAutoStart;
//// MSP Data Handling ///////
bool NextPacketIsDataUl = false;  // if true the next packet will contain the uplink data (instead of channels)
char backpackVersion[32] = "";

////////////SYNC PACKET/////////
/// sync packet spamming on mode change vars ///
#define syncSpamAmount 3
#define syncSpamAmountAfterRateChange 10
volatile uint8_t syncSpamCounter = 0;
volatile uint8_t syncSpamCounterAfterRateChange = 0;
uint32_t rfModeLastChangedMS = 0;
uint32_t SyncPacketLastSent = 0;
#if !defined(ZARNITSA_SLOW_LINK)
static enum { stbIdle, stbRequested, stbBoosting } syncTelemBoostState = stbIdle;
#endif
////////////////////////////////////////////////

static volatile uint32_t LastTLMpacketRecv_Ms = 0;
static uint32_t LinkStatsLastReported_Ms = 0;
static uint32_t RxDisconnected_Ms = 0;
static volatile bool commitInProgress = false;

LQCALC<100> LqTQly;

volatile bool busyTransmitting;
static volatile bool ModelUpdatePending;

#if defined(ZARNITSA_SLOW_LINK)
Zarnitsa::RateRequest operatorRate;
static Zarnitsa::RatioRecovery ratioRecovery;
static Zarnitsa::CommitSlots commitSlots;
static bool retunePending = false;
static Zarnitsa::BindRequest bindRequest;
static Zarnitsa::ModelRate modelRate;
static volatile uint8_t rateInFlight = Zarnitsa::rateCount;
static uint32_t pairSessionMs; // exclude RX reports from an earlier link/model

bool Zarnitsa::readPairStats(PairStatsFrame &frame)
{
  const auto *rate = ExpressLRS_currAirRate_Modparams;
  if (!rate || InBindingMode || ModelUpdatePending || firmwareOptions.is_airport ||
      (connectionState != connected && connectionState != disconnected))
    return false;

  const PairLink link = connectionState != connected ? down : connectionHasModelMatch ? linked : unmatched;
  frame = pairStats(*rate, link, ExpressLRS_currTlmDenom, pairSessionMs, crsfRouter.crsf_crc);
  return true;
}

bool TlmRatioPending()
{
  return ratioRecovery.pending();
}

// A deliberate restart is not the short RF dropout covered by the
// delayed "telemetry lost" callout. No old reply may attest to a new link.
static void resetDownlink()
{
  LastTLMpacketRecv_Ms = 0;
  RxDisconnected_Ms = 0;
  LqTQly.reset100();
  linkStats.uplink_Link_quality = linkStats.downlink_Link_quality = 0;
  linkStats.uplink_RSSI_1 = linkStats.uplink_RSSI_2 = 0;
  linkStats.downlink_RSSI_1 = linkStats.downlink_RSSI_2 = 0;
  linkStats.uplink_SNR = linkStats.downlink_SNR = 0;
  pairSessionMs = millis();
  connectionHasModelMatch = false;
  operatorRate.cancel();
}

bool ICACHE_RAM_ATTR RateLinkReady()
{
  if (connectionState != connected || !connectionHasModelMatch || InBindingMode || ModelUpdatePending ||
      ratioRecovery.pending() || !handset)
    return false;
#if defined(ZARNITSA_SESSION_LINK)
  // At 1:16 the first downlink belongs to the session handshake. Never
  // start the 40-slot readiness timer against the old sequence.
  if (!SessionLink_IsActive())
    return false;
#endif
  const uint32_t lastRc = handset->GetRCdataLastRecv();
  return Zarnitsa::handsetReady(lastRc, micros());
}
#endif

uint8_t MSPDataPackage[5];
#define BindingSpamAmount 25
static volatile uint8_t BindingSendCount;
bool RxWiFiReadyToSend = false;

static TxTlmRcvPhase_e TelemetryRcvPhase = ttrpTransmitting;
StubbornReceiver DataDlReceiver;
StubbornSender DataUlSender;
uint8_t CRSFinBuffer[CRSF_MAX_PACKET_LEN+1];

CRSFRouter crsfRouter;
TXModuleEndpoint crsfTransmitter;
TXOTAConnector otaConnector;
TXUSBConnector usbConnector;
CRSFParser crsfParser;

device_affinity_t ui_devices[] = {
  {&Handset_device, 1},
  {&LED_device, 0},
  {&RGB_device, 0},
  {&TXLUA_device, 1},
  {&ADC_device, 1},
  {&WIFI_device, 0},
  {&Button_device, 0},
#if defined(PLATFORM_ESP32)
  {&Backpack_device, 0},
  {&BLE_device, 0},
#if !defined(PLATFORM_ESP32_C3)
  {&Screen_device, 0},
  {&Gsensor_device, 0},
  {&Thermal_device, 0},
  {&PDET_device, 0},
#endif
#endif
  {&VTX_device, 0}
};

static bool diversityAntennaState = LOW;

// TX12 and Micro 1W each have one SX1280. Compile out unreachable Gemini
// buffering and dual synthesizer switching in these IRAM-constrained images.
#if defined(ZN_SINGLE_TX)
static constexpr bool inGeminiMode() { return false; }
static constexpr bool dualTx() { return false; }
static constexpr bool splitFrequencies() { return false; }
#else
static bool dualTx() { return isDualRadio(); }
static bool inGeminiMode()
{
    return isDualRadio() && config.GetAntennaMode() == TX_RADIO_MODE_GEMINI;
}
static bool splitFrequencies() { return inGeminiMode() || FHSSuseDualBand; }
#endif

void switchDiversityAntennas()
{
  if (GPIO_PIN_ANT_CTRL != UNDEF_PIN)
  {
    diversityAntennaState = !diversityAntennaState;
    digitalWrite(GPIO_PIN_ANT_CTRL, diversityAntennaState);
  }
}

void ICACHE_RAM_ATTR LinkStatsFromOta(OTA_LinkStats_s * const ls)
{
  int8_t snrScaled = ls->SNR;
  DynamicPower_TelemetryUpdate(snrScaled);

  // Antenna is the high bit in the RSSI_1 value
  // RSSI received is signed, inverted polarity (positive value = -dBm)
  // OpenTX's value is signed and will display +dBm and -dBm properly
  linkStats.uplink_RSSI_1 = -(ls->uplink_RSSI_1);
  linkStats.uplink_RSSI_2 = -(ls->uplink_RSSI_2);
  linkStats.uplink_Link_quality = ls->lq;
#if defined(DEBUG_FREQ_CORRECTION)
  // Don't descale the FreqCorrection value being send in SNR
  linkStats.uplink_SNR = snrScaled;
#else
  linkStats.uplink_SNR = SNR_DESCALE(snrScaled);
#endif
  linkStats.active_antenna = ls->antenna;
  connectionHasModelMatch = ls->modelMatch;
  // -- downlink_SNR / downlink_RSSI is updated for any packet received, not just Linkstats
  // -- uplink_TX_Power is updated when sending to the handset, so it updates when missing telemetry
  // -- rf_mode is updated when we change rates
  // -- downlink_Link_quality is updated before the LQ period is incremented

  // The Rx only has a single radio.  Force the Tx out of Gemini mode.
  if (inGeminiMode() && !ls->trueDiversityAvailable)
  {
      config.SetAntennaMode(TX_RADIO_MODE_SWITCH);
  }
}

/***
 * @brief Receive downlink data from payload buffers in OTA_Packet_s structures and merge Gemini payload buffers
 * @param pi1 packageIndex from Radio.RXdataBuffer
 * @param pi2 packageIndex from Radio.RXdataBufferSecond (not used if not Gemini)
 * @param data1 pointer to payload from Radio.RXdataBuffer
 * @param data2 pointer to payload from Radio.RXdataBufferSecond (not used if not Gemini)
 * @param dataLen sizeof payload data in both data1 and data2
 * @param stubbornAck StubbornSender ack bit from either buffer (should be same)
 */
void ICACHE_RAM_ATTR ProcessOtaDataDl(uint8_t pi1, uint8_t pi2, uint8_t *data1, uint8_t *data2, size_t dataLen, bool stubbornAck)
{
  static uint8_t packageIndexRadio1 = 0xFF;
  static uint8_t packageIndexRadio2 = 0xFF;
  constexpr size_t geminiSpanBufferSize = 2 * ELRS8_DATA_DL_BYTES_PER_CALL; // 2 * whatever the largest payload will be
  static uint8_t geminiSpanBuffer[geminiSpanBufferSize] = {0};

  // Gemini downlink data transfer uses both radios to double to downlink data instead of being redundant copies
  // Build the "span" buffer from the two downlink packet buffers as the two halves come in
  if (inGeminiMode())
  {
      if (Radio.GetProcessingPacketRadio() == SX12XX_Radio_1)
      {
          packageIndexRadio1 = pi1;
          memcpy(geminiSpanBuffer, data1, dataLen);
      }
      else
      {
          packageIndexRadio2 = pi1;
          memcpy(&geminiSpanBuffer[dataLen], data1, dataLen);
      }

      if (Radio.GetProcessingPacketRadio() == SX12XX_Radio_1 && Radio.hasSecondRadioGotData)
      {
          packageIndexRadio2 = pi2;
          memcpy(&geminiSpanBuffer[dataLen], data2, dataLen);
      }
      else if (Radio.GetProcessingPacketRadio() == SX12XX_Radio_2 && Radio.hasSecondRadioGotData)
      {
          packageIndexRadio1 = pi2;
          memcpy(geminiSpanBuffer, data2, dataLen);
      }

      if (packageIndexRadio1 == packageIndexRadio2 && packageIndexRadio1 != 0xFF)
      {
          DataUlSender.ConfirmCurrentPayload(stubbornAck);
          DataDlReceiver.ReceiveData(packageIndexRadio1, geminiSpanBuffer, 2 * dataLen);
          packageIndexRadio1 = 0xFF;
          packageIndexRadio2 = 0xFF;
      }
  }
  else
  {
      DataUlSender.ConfirmCurrentPayload(stubbornAck);
      DataDlReceiver.ReceiveData(pi1, data1, dataLen);
  }
}

static bool ICACHE_RAM_ATTR ProcessDownlinkPacket(SX12xxDriverCommon::rx_status const status)
{
  if (status != SX12xxDriverCommon::SX12XX_RX_OK)
  {
    DBGLN("TLM HW CRC error");
    return false;
  }

  OTA_Packet_s * const otaPktPtr = (OTA_Packet_s * const)Radio.RXdataBuffer;
  OTA_Packet_s * const otaPktPtrSecond = (OTA_Packet_s * const)Radio.RXdataBufferSecond;

  if (!OtaValidatePacketCrc(otaPktPtr))
  {
    DBGLN("TLM crc error");
    return false;
  }
#if defined(ZARNITSA_AIR_CRYPTO)
  AirCrypto_CryptPacket(otaPktPtr);
#endif

  LastTLMpacketRecv_Ms = millis();
#if defined(ZARNITSA_SLOW_LINK)
  modelRate.onDownlink();
#endif
  LqTQly.add();

#if !defined(ZN_SINGLE_TX)
  Radio.CheckForSecondPacket();
  if (Radio.hasSecondRadioGotData)
  {
    if (!OtaValidatePacketCrc(otaPktPtrSecond))
    {
      Radio.hasSecondRadioGotData = false;
    }
#if defined(ZARNITSA_AIR_CRYPTO)
    else
    {
      AirCrypto_CryptPacket(otaPktPtrSecond);
    }
#endif
  }
#endif

  Radio.GetLastPacketStats();
  linkStats.downlink_SNR = SNR_DESCALE(Radio.LastPacketSNRRaw);
  linkStats.downlink_RSSI_1 = Radio.LastPacketRSSI;
  linkStats.downlink_RSSI_2 = Radio.LastPacketRSSI2;

  // Full res mode
  if (OtaIsFullRes)
  {
    OTA_Packet8_s * const ota8 = (OTA_Packet8_s * const)otaPktPtr;
    OTA_Packet8_s * const ota8Second = (OTA_Packet8_s * const)otaPktPtrSecond;

    switch (otaPktPtr->std.type)
    {
      case PACKET_TYPE_LINKSTATS:
        LinkStatsFromOta(&ota8->data_dl.ul_link_stats.stats);

        ProcessOtaDataDl(
          ota8->data_dl.packageIndex, ota8Second->data_dl.packageIndex,
          ota8->data_dl.ul_link_stats.payload,
          ota8Second->data_dl.ul_link_stats.payload,
          sizeof(ota8->data_dl.ul_link_stats.payload),
          ota8->data_dl.stubbornAck
        );
        break;

      case PACKET_TYPE_DATA:
        if (firmwareOptions.is_airport)
        {
          OtaUnpackAirportData(otaPktPtr, &apOutputBuffer);
        }
        else
        {
          ProcessOtaDataDl(
            ota8->data_dl.packageIndex, ota8Second->data_dl.packageIndex,
            ota8->data_dl.payload,
            ota8Second->data_dl.payload,
            sizeof(ota8->data_dl.payload),
            ota8->data_dl.stubbornAck
          );
        }
        break;

#if defined(AUTO_TUNE) || defined(ZARNITSA_SESSION_LINK)
      case PACKET_TYPE_AUTOTUNE:
#if defined(ZARNITSA_SESSION_LINK)
        if (ota8->autotune.autotune.kind == SESSIONLINK_PKT_KIND)
        {
          SessionLink_TxReceive(&ota8->autotune.autotune);
          break;
        }
#endif
#if defined(AUTO_TUNE)
        AutoTune_TxReceive(&ota8->autotune.autotune);
#endif
        break;
#endif
    }
  }
  // Std res mode
  else
  {
    switch (otaPktPtr->std.type)
    {
      case PACKET_TYPE_LINKSTATS:
        LinkStatsFromOta(&otaPktPtr->std.data_dl.ul_link_stats.stats);

        ProcessOtaDataDl(
          otaPktPtr->std.data_dl.packageIndex, otaPktPtrSecond->std.data_dl.packageIndex,
          otaPktPtr->std.data_dl.ul_link_stats.payload,
          otaPktPtrSecond->std.data_dl.ul_link_stats.payload,
          sizeof(otaPktPtr->std.data_dl.ul_link_stats.payload),
          otaPktPtr->std.data_dl.stubbornAck
        );
        break;

      case PACKET_TYPE_DATA:
        if (firmwareOptions.is_airport)
        {
          OtaUnpackAirportData(otaPktPtr, &apOutputBuffer);
        }
        else
        {
          ProcessOtaDataDl(
            otaPktPtr->std.data_dl.packageIndex, otaPktPtrSecond->std.data_dl.packageIndex,
            otaPktPtr->std.data_dl.payload,
            otaPktPtrSecond->std.data_dl.payload,
            sizeof(otaPktPtr->std.data_dl.payload),
            otaPktPtr->std.data_dl.stubbornAck
          );
        }
        break;

#if defined(AUTO_TUNE) || defined(ZARNITSA_SLOW_LINK) || defined(ZARNITSA_SESSION_LINK)
      case PACKET_TYPE_AUTOTUNE:
#if defined(ZARNITSA_SLOW_LINK)
        if (otaPktPtr->std.autotune.kind == Zarnitsa::rateReadyKind)
        {
          if (ratioRecovery.pending())
            ratioRecovery.confirm(otaPktPtr->std.autotune.applyNonce, OtaNonce);
          else if (RateLinkReady() && !isArmed)
            operatorRate.confirm(otaPktPtr->std.autotune.applyNonce, OtaNonce);
          break;
        }
#endif
#if defined(ZARNITSA_SESSION_LINK)
        if (otaPktPtr->std.autotune.kind == SESSIONLINK_PKT_KIND)
        {
          SessionLink_TxReceive(&otaPktPtr->std.autotune);
          break;
        }
#endif
#if defined(AUTO_TUNE)
        AutoTune_TxReceive(&otaPktPtr->std.autotune);
#endif
        break;
#endif
    }
  }

  return true;
}

expresslrs_tlm_ratio_e ICACHE_RAM_ATTR UpdateTlmRatioEffective()
{
  expresslrs_tlm_ratio_e ratioConfigured = (expresslrs_tlm_ratio_e)config.GetTlm();
  // default is suggested rate for TLM_RATIO_STD/TLM_RATIO_DISARMED
  expresslrs_tlm_ratio_e retVal = ExpressLRS_currAirRate_Modparams->TLMinterval;
  bool updateTelemDenom = true;

#if !defined(ZARNITSA_SLOW_LINK)
  // TLM ratio is boosted until there is one complete sync cycle with no BoostRequest
  if (syncTelemBoostState == stbBoosting)
  {
    syncTelemBoostState = stbIdle;
  }

  if (syncTelemBoostState == stbRequested)
  {
    syncTelemBoostState = stbBoosting;
    retVal = TLM_RATIO_1_2;
  }
  else
#endif
  // If Armed, telemetry is disabled, otherwise use STD
  if (ratioConfigured == TLM_RATIO_DISARMED)
  {
    if (isArmed)
    {
      retVal = TLM_RATIO_NO_TLM;
      // Avoid updating ExpressLRS_currTlmDenom until connectionState == disconnected
      if (connectionState == connected)
        updateTelemDenom = false;
    }
  }
  else if (ratioConfigured != TLM_RATIO_STD)
  {
    retVal = ratioConfigured;
  }

  if (updateTelemDenom)
  {
    uint8_t newTlmDenom = TLMratioEnumToValue(retVal);
    // Delay going into disconnected state when the TLM ratio increases
    if (connectionState == connected && ExpressLRS_currTlmDenom > newTlmDenom)
      LastTLMpacketRecv_Ms = SyncPacketLastSent;
#if defined(ZARNITSA_SLOW_LINK)
    ratioRecovery.changed(ExpressLRS_currTlmDenom, newTlmDenom);
#endif
    ExpressLRS_currTlmDenom = newTlmDenom;
  }

  return retVal;
}

void ICACHE_RAM_ATTR GenerateSyncPacketData(OTA_Sync_s * const syncPtr)
{
#if defined(ZARNITSA_SLOW_LINK)
  const uint8_t SwitchEncMode = OtaSwitchModeCurrent;
  // Only the cleared rateSync branch may override the actual on-air SF.
  const uint8_t Index = ExpressLRS_currAirRate_Modparams->index;
#else
  const uint8_t SwitchEncMode = config.GetSwitchMode();
  const uint8_t Index = syncSpamCounter ? config.GetRate() : ExpressLRS_currAirRate_Modparams->index;
#endif

  if (syncSpamCounter)
    --syncSpamCounter;

  if (syncSpamCounterAfterRateChange && Index == ExpressLRS_currAirRate_Modparams->index)
  {
    --syncSpamCounterAfterRateChange;
    if (connectionState == connected) // We are connected again after a rate change.  No need to keep spaming sync.
      syncSpamCounterAfterRateChange = 0;
  }

  SyncPacketLastSent = millis();

  expresslrs_tlm_ratio_e newTlmRatio = UpdateTlmRatioEffective();

  syncPtr->fhssIndex = FHSSgetCurrIndex();
  syncPtr->nonce = OtaNonce;
  syncPtr->rfRateEnum = get_elrs_airRateConfig(Index)->enum_rate;
  syncPtr->switchEncMode = SwitchEncMode;
  syncPtr->newTlmRatio = newTlmRatio - TLM_RATIO_NO_TLM;
  syncPtr->geminiMode = inGeminiMode();
  syncPtr->otaProtocol = config.GetLinkMode();
  syncPtr->UID4 = UID[4];
  syncPtr->UID5 = UID[5];

  // For model match, the last byte of the binding ID is XORed with the inverse of the modelId
  if (!InBindingMode && config.GetModelMatch())
  {
    syncPtr->UID5 ^= (~crsfTransmitter.modelId) & MODELMATCH_MASK;
  }
}

uint8_t adjustPacketRateForBaud(const uint8_t rateIndex)
{
  return get_elrs_HandsetRate_max(rateIndex, handset->getMinPacketInterval());
}

uint8_t adjustSwitchModeForAirRate(OtaSwitchMode_e eSwitchMode, uint8_t packetSize)
{
    // Only the fullres modes have 3 switch modes, so reset the switch mode if outside the
    // range for 4ch mode
    if (packetSize == OTA4_PACKET_SIZE && eSwitchMode > smHybridOr16ch)
        return smWideOr8ch;
    return eSwitchMode;
}

void SetRFLinkRate(uint8_t index) // Set speed of RF link
{
#if defined(ZARNITSA_SLOW_LINK)
  static bool wasBinding = false;
  if (isArmed && ExpressLRS_currAirRate_Modparams && !wasBinding)
    index = ExpressLRS_currAirRate_Modparams->index;
  auto *const ModParams = InBindingMode ? &ZarnitsaBindMod : get_elrs_airRateConfig(index);
  auto *const RFperf = InBindingMode ? &ZarnitsaBindPerf : get_elrs_RFperfParams(index);
#else
  expresslrs_mod_settings_s *const ModParams = get_elrs_airRateConfig(index);
  expresslrs_rf_pref_params_s *const RFperf = get_elrs_RFperfParams(index);
#endif
  // Binding always uses invertIQ
  bool invertIQ = InBindingMode || (UID[5] & 0x01);
  OtaSwitchMode_e newSwitchMode = (OtaSwitchMode_e)config.GetSwitchMode();

  bool subGHz = FHSSconfig->freq_center < 1000000000;
#if defined(RADIO_LR1121)
  if (FHSSuseDualBand && subGHz)
  {
      subGHz = FHSSconfigDualBand->freq_center < 1000000000;
  }
#endif

  if ((ModParams == ExpressLRS_currAirRate_Modparams)
    && (RFperf == ExpressLRS_currAirRate_RFperfParams)
    && (subGHz || invertIQ == Radio.IQinverted)
    && (OtaSwitchModeCurrent == newSwitchMode)
#if defined(ZARNITSA_SLOW_LINK)
    && !wasBinding
#endif
    && (!InBindingMode))  // binding mode must always execute code below to set frequency
    return;

  DBGLN("set rate %u", index);
  uint32_t interval = ModParams->interval;
#if defined(ZARNITSA_SLOW_LINK)
  // Replacing a longer running alarm with a shorter one can miss the compare.
  const bool restartTimer = hwTimer::running;
  if (restartTimer)
    hwTimer::stop();
  wasBinding = InBindingMode;
  commitSlots.reset(0); // the new waveform starts a fresh slot clock below
  retunePending = false; // Radio.Config below selects the initial hop
  NextPacketIsDataUl = true; // allow the initial SYNC at nonce 1
  TelemetryRcvPhase = ttrpTransmitting;
  resetDownlink();
  syncSpamCounterAfterRateChange = InBindingMode ? 0 : syncSpamAmountAfterRateChange;
#endif
#if defined(DEBUG_FREQ_CORRECTION) && defined(RADIO_SX128X)
  interval = interval * 12 / 10; // increase the packet interval by 20% to allow adding packet header
#endif
  hwTimer::updateInterval(interval);

#if defined(RADIO_LR1121)
  FHSSusePrimaryFreqBand = !RadioBandMod::isB2G4(ModParams->radio_type);
  FHSSuseDualBand = RadioBandMod::isBDUAL(ModParams->radio_type);
#endif

  Radio.Config(ModParams->bw, ModParams->sf, ModParams->cr, FHSSgetInitialFreq(),
               ModParams->PreambleLen, invertIQ, ModParams->PayloadLength
#if defined(RADIO_SX128X)
               , OtaGetUidSeed(), OtaCrcInitializer, ModParams->radio_type
#endif
#if defined(RADIO_LR1121)
               , ModParams->radio_type, (uint8_t)UID[5], (uint8_t)UID[4]
#endif
               );

#if defined(RADIO_LR1121)
  if (FHSSuseDualBand)
  {
    Radio.Config(ModParams->bw2, ModParams->sf2, ModParams->cr2, FHSSgetInitialGeminiFreq(),
                ModParams->PreambleLen2, invertIQ, ModParams->PayloadLength,
                ModParams->radio_type, (uint8_t)UID[5], (uint8_t)UID[4], SX12XX_Radio_2);
  }
#endif

  Radio.FuzzySNRThreshold = (RFperf->DynpowerSnrThreshUp == DYNPOWER_SNR_THRESH_NONE) ? 0 : (RFperf->DynpowerSnrThreshUp - RFperf->DynpowerSnrThreshDn);

  if (splitFrequencies())
  {
    Radio.SetFrequencyReg(FHSSgetInitialGeminiFreq(), SX12XX_Radio_2, false);
  }

  // InitialFreq has been set, so lets also reset the FHSS Idx and Nonce.
  FHSSsetCurrIndex(0);
  OtaNonce = 0;
#if defined(ZARNITSA_AIR_CRYPTO)
  AirCrypto_NonceSync(0);
#endif
#if defined(AUTO_TUNE)
  AutoTune_ResetLink();
#endif
#if defined(ZARNITSA_SESSION_LINK)
  SessionLink_RadioReapply();
#endif

  OtaUpdateSerializers(newSwitchMode, ModParams->PayloadLength);
  DataUlSender.setMaxPackageIndex(ELRS_MSP_MAX_PACKAGES);
  DataDlReceiver.setMaxPackageIndex(OtaIsFullRes ? ELRS8_DATA_DL_MAX_PACKAGES : ELRS4_DATA_DL_MAX_PACKAGES);

#if defined(ZARNITSA_SLOW_LINK)
  // The module display runs on the other core. Publish only after Radio.Config.
  __atomic_store_n(&ExpressLRS_currAirRate_Modparams, ModParams, __ATOMIC_RELEASE);
#else
  ExpressLRS_currAirRate_Modparams = ModParams;
#endif
  ExpressLRS_currAirRate_RFperfParams = RFperf;
  linkStats.rf_Mode = ModParams->enum_rate;

#if defined(ZARNITSA_SLOW_LINK)
  // Keep EdgeTX/CRSF responsive while the RF link samples the latest sticks.
  handset->setPacketInterval(Zarnitsa::mixerPeriod(interval, std::max(5000, handset->getMinPacketInterval())));
#else
  handset->setPacketInterval(interval * ExpressLRS_currAirRate_Modparams->numOfSends);
#endif
  setConnectionState(disconnected);
  rfModeLastChangedMS = millis();
#if defined(ZARNITSA_SLOW_LINK)
  LbtEnableIfRequired(); // the RSSI settling time depends on the new SF
  if (LbtIsEnabled)
  {
    // Config leaves the radio in standby. Listen before the first TX,
    // not just after the first completed hop.
    Radio.RXnb();
    LbtCcaTimerStart();
  }
  if (restartTimer)
    hwTimer::resume();
#endif
}

#if defined(ZARNITSA_SLOW_LINK)
static void ICACHE_RAM_ATTR traceSlot(Zarnitsa::TraceKind kind, uint32_t lastRc)
{
  if (InBindingMode || firmwareOptions.is_airport) return;
  const bool reply = kind == Zarnitsa::telemetry && !splitFrequencies();
  Zarnitsa::trace.record(millis(), OtaNonce, ExpressLRS_currAirRate_Modparams->interval,
                         ExpressLRS_currTlmDenom, kind, FHSSgetCurrChannel(reply), -128,
                         lastRc ? Zarnitsa::traceAge((micros() - lastRc) / 1000U) : UINT16_MAX);
}
#endif

static void prepareNextSlot();

void ICACHE_RAM_ATTR SendRCdataToRF()
{
  // Do not send a stale channels packet to the RX if one has not been received from the handset
  // Only legacy builds allow bench transmission without a first input.
  bool dontSendChannelData = false;
#if defined(ZARNITSA_SLOW_LINK)
  Zarnitsa::RcFrame input;
  handset->readFromISR(input);
  const uint32_t lastRcData = input.received;
  const uint32_t *rcChannels = input.channels;
  if (!InBindingMode && !firmwareOptions.is_airport && !Zarnitsa::handsetReady(lastRcData, micros()))
#else
  const uint32_t lastRcData = handset->GetRCdataLastRecv();
  const uint32_t *rcChannels = ChannelData;
  if (!InBindingMode && lastRcData && (micros() - lastRcData > 1000000))
#endif
  {
#if defined(ZARNITSA_SLOW_LINK)
    if (lastRcData)
      handset->expireRC(lastRcData);
#endif
    // The tx is in Mavlink mode and without a valid crsf or RC input.  Do not send stale or fake zero packet RC!
    // Only send SYNC and DATA packets.
    if (config.GetLinkMode() == TX_MAVLINK_MODE)
    {
      dontSendChannelData = true;
    }
    else
    {
#if defined(ZARNITSA_SLOW_LINK)
      traceSlot(Zarnitsa::noInput, lastRcData);
      // There will be no TX_DONE to advance this hop or open the downlink.
      prepareNextSlot();
#endif
      return;
    }
  }

  busyTransmitting = true;

  uint32_t const now = millis();
  // ESP requires word aligned buffer
  WORD_ALIGNED_ATTR OTA_Packet_s otaPkt = {0};
#if defined(ZARNITSA_SESSION_LINK)
  bool sendingSession = false;
#endif
#if defined(AUTO_TUNE)
  bool sendingMapConfirmation = false;
#endif
  static uint8_t syncSlot;

  const bool isTlmDisarmed = config.GetTlm() == TLM_RATIO_DISARMED;
  uint32_t SyncInterval = (connectionState == connected && !isTlmDisarmed) ? ExpressLRS_currAirRate_RFperfParams->SyncPktIntervalConnected : ExpressLRS_currAirRate_RFperfParams->SyncPktIntervalDisconnected;
  bool skipSync = InBindingMode ||
    // TLM_RATIO_DISARMED keeps sending sync packets even when armed until the RX stops sending telemetry and the TLM=Off has taken effect
    (isTlmDisarmed && isArmed && (ExpressLRS_currTlmDenom == 1));

  uint8_t NonceFHSSresult = OtaNonce % ExpressLRS_currAirRate_Modparams->FHSShopInterval;

  // At low rates even two consecutive service frames can starve the FC.
#if defined(ZARNITSA_SLOW_LINK)
  // If the first slot of a rendezvous hop is telemetry, reserve its only
  // uplink for SYNC by sending RC on the preceding hop. Otherwise service
  // traffic at 1:2 can repeatedly consume the receiver's acquisition window.
  const bool reserveSync = connectionState == disconnected && !InBindingMode && NonceFHSSresult == 1 &&
      FHSSisTelemetrySlot(OtaNonce + 1, ExpressLRS_currTlmDenom) &&
      FHSSsequence[(FHSSgetCurrIndex() + 1) % FHSSgetSequenceCount()] == sync_channel;
  const bool wideRC = !InBindingMode && !firmwareOptions.is_airport && OtaSwitchModeCurrent == smWideOr8ch;
  const bool timed = connectionState == connected && !InBindingMode && !firmwareOptions.is_airport &&
                     !dontSendChannelData && ExpressLRS_currTlmDenom >= 4;
  const bool recover = timed && !isArmed && NextPacketIsDataUl &&
                       ratioRecovery.due(OtaNonce, ExpressLRS_currTlmDenom);
  if ((timed && !recover && !Zarnitsa::serviceSlot(OtaNonce, ExpressLRS_currTlmDenom)) ||
      reserveSync || Zarnitsa::reserveWideRc(OtaNonce, ExpressLRS_currTlmDenom, wideRC,
                                            connectionState == disconnected && FHSSonSyncChannel()))
    NextPacketIsDataUl = false;
  const bool allowSpam = NextPacketIsDataUl || dontSendChannelData;
  skipSync |= !allowSpam;
  // Announce once on the old link, then restart on the common SYNC channel.
  // Do not send the usual three advance notices: RX leaves on the first one.
#if defined(AUTO_TUNE)
  const bool mapPending = AutoTune_TxPending();
#else
  const bool mapPending = false;
#endif
  const bool canNegotiate = allowSpam && !dontSendChannelData && !isArmed && RateLinkReady() && !syncSpamCounter;
  const bool poll = recover || (canNegotiate && !mapPending && operatorRate.startPoll(OtaNonce));
  const uint8_t requested = canNegotiate ? operatorRate.waiting(mapPending) : Zarnitsa::rateCount;
  const bool rateSync = requested < Zarnitsa::rateCount;
#else
  constexpr bool timed = false;
  const bool allowSpam = true;
  const bool poll = false;
  const bool rateSync = false;
#endif
  const bool spam = (syncSpamCounter || (syncSpamCounterAfterRateChange && FHSSonSyncChannel())) &&
                    (timed || NonceFHSSresult == 1 || NonceFHSSresult == 2);
  if (!InBindingMode && allowSpam && (poll || rateSync || spam))
  {
    otaPkt.std.type = PACKET_TYPE_SYNC;
    GenerateSyncPacketData(OtaIsFullRes ? &otaPkt.full.sync.sync : &otaPkt.std.sync);
#if defined(ZARNITSA_SLOW_LINK)
    otaPkt.std.sync.ratePoll = poll;
    if (recover && ratioRecovery.pending())
      ratioRecovery.poll(OtaNonce);
    if (rateSync)
      otaPkt.std.sync.rfRateEnum = get_elrs_airRateConfig(requested)->enum_rate;
#endif
    syncSlot = 0; // reset the sync slot in case the new rate (after the syncspam) has a lower FHSShopInterval
  }
  // Regular sync rotates through 4x slots, twice on each slot, and telemetry pushes it to the next slot up
  // But only on the sync FHSS channel and with a timed delay between them
  else if ((!skipSync) && (timed || (syncSlot / 2) <= NonceFHSSresult) && (now - SyncPacketLastSent > SyncInterval) && FHSSonSyncChannel())
  {
    otaPkt.std.type = PACKET_TYPE_SYNC;
    GenerateSyncPacketData(OtaIsFullRes ? &otaPkt.full.sync.sync : &otaPkt.std.sync);
    syncSlot = (syncSlot + 1) % (ExpressLRS_currAirRate_Modparams->FHSShopInterval * 2);
  }
  else
  {
    if (firmwareOptions.is_airport)
    {
      OtaPackAirportData(&otaPkt, &apInputBuffer);
    }
#if defined(ZARNITSA_SESSION_LINK)
    else if (NextPacketIsDataUl && !dontSendChannelData && !InBindingMode &&
             SessionLink_TxGetPacket(OtaIsFullRes ? &otaPkt.full.autotune.autotune : &otaPkt.std.autotune))
    {
      // Same arbitration as MSP: never displace SYNC or two RC frames in a row.
      sendingSession = true;
      otaPkt.std.type = PACKET_TYPE_AUTOTUNE;
      NextPacketIsDataUl = false;
    }
#endif
#if defined(AUTO_TUNE)
    else if (NextPacketIsDataUl && !dontSendChannelData && !InBindingMode &&
             AutoTune_TxGetConfirmation(OtaIsFullRes ? &otaPkt.full.autotune.autotune : &otaPkt.std.autotune))
    {
      // Same arbitration as MSP: never displace SYNC or two RC frames in a row.
      sendingMapConfirmation = true;
      otaPkt.std.type = PACKET_TYPE_AUTOTUNE;
      NextPacketIsDataUl = false;
    }
#endif
    else if (InBindingMode || (NextPacketIsDataUl && DataUlSender.IsActive()) || dontSendChannelData)
    {
      otaPkt.std.type = PACKET_TYPE_DATA;
      if (OtaIsFullRes)
      {
        otaPkt.full.data_ul.packageIndex = DataUlSender.GetCurrentPayload(
          otaPkt.full.data_ul.payload,
          sizeof(otaPkt.full.data_ul.payload));
        if (config.GetLinkMode() == TX_MAVLINK_MODE)
          otaPkt.full.data_ul.stubbornAck = DataDlReceiver.GetCurrentConfirm();
      }
      else
      {
        otaPkt.std.data_ul.packageIndex = DataUlSender.GetCurrentPayload(
          otaPkt.std.data_ul.payload,
          sizeof(otaPkt.std.data_ul.payload));
        if (config.GetLinkMode() == TX_MAVLINK_MODE)
          otaPkt.std.data_ul.stubbornAck = DataDlReceiver.GetCurrentConfirm();
      }

      // send channel data next so the channel messages also get sent during data uplink transmissions
      NextPacketIsDataUl = false;
      // counter can be increased even for normal DataUl messages since it's reset if a real bind message should be sent
      BindingSendCount++;
#if !defined(ZARNITSA_SLOW_LINK)
      // A boost would silently replace the TIME schedule with 1:2.
      // If not in TlmBurst, request a sync packet soon to trigger higher download bandwidth for reply
      if (syncTelemBoostState == stbIdle)
        syncSpamCounter = 1;
      syncTelemBoostState = stbRequested;
#endif
    }
    else
    {
      // always enable DataUl after a channel package since the slot is only used if DataUlSender has data to send
      NextPacketIsDataUl = true;

      OtaPackChannelData(&otaPkt, rcChannels, DataDlReceiver.GetCurrentConfirm());
    }
  }

#if defined(ZARNITSA_SLOW_LINK)
  if (otaPkt.std.type == PACKET_TYPE_SYNC)
  {
#if defined(ZN_SNAPSHOT)
    auto &sync = otaPkt.std.sync;
    if (sync.switchEncMode)
      sync.rfRateEnum = Zarnitsa::snapshotSync(sync.rfRateEnum, linkStats.uplink_TX_Power);
#endif
    NextPacketIsDataUl = false;
  }
#endif
#if defined(ZARNITSA_AIR_CRYPTO)
  // Encrypt the payload before the CRC seals the on-air bytes; no-op unless
  // the session crypto layer is active (SYNC always stays plaintext)
  AirCrypto_CryptPacket(&otaPkt);
#endif
  ///// Next, Calculate the CRC and put it into the buffer /////
  OtaGeneratePacketCrc(&otaPkt);

  SX12XX_Radio_Number_t transmittingRadio = SX12XX_Radio_All;

  if (dualTx())
  {
    // Single antenna modes: tx on one antenna, and true diversity rx for tlm reception.
    switch (config.GetAntennaMode())
    {
    case TX_RADIO_MODE_ANT_1:
      transmittingRadio = SX12XX_Radio_1;
      break;
    case TX_RADIO_MODE_ANT_2:
      transmittingRadio = SX12XX_Radio_2;
      break;
    case TX_RADIO_MODE_SWITCH:
      static boolean toggle = false;
      transmittingRadio = (toggle ^= true) ? SX12XX_Radio_1 : SX12XX_Radio_2;
      break;
    default:
      break;
    }
  }

#if defined(Regulatory_Domain_EU_CE_2400)
  transmittingRadio = LbtChannelIsClear(transmittingRadio);   // weed out the radio(s) if channel in use

  if (transmittingRadio == SX12XX_Radio_NONE)
  {
#if defined(ZARNITSA_SLOW_LINK)
    traceSlot(Zarnitsa::lbt, lastRcData);
    // No physical transmission, so release the slot just like stale RC.
    // A synthetic TX_DONE in the shared deferred queue can be dropped or
    // arrive after a mode change. Do not acknowledge an unsent rate change.
    prepareNextSlot();
    busyTransmitting = false;
#else
    // No packet will be sent due to LBT.
    // Defer TXdoneCallback() to prepare for TLM when the IRQ is normally triggered.
    deferExecutionMicros(ExpressLRS_currAirRate_RFperfParams->TOA, Radio.TXdoneCallback);
#endif
  }
  else
#endif
  {
#if defined(ZARNITSA_SESSION_LINK)
    if (sendingSession)
      SessionLink_TxPacketSent();
#endif
#if defined(AUTO_TUNE)
    // Session traffic uses the same packet type but never confirms a map.
    if (sendingMapConfirmation)
      AutoTune_TxConfirmationSent();
#endif
#if defined(ZARNITSA_SLOW_LINK)
    if (allowSpam && rateSync)
      rateInFlight = requested; // never commit an LBT-suppressed announcement
    traceSlot(otaPkt.std.type == PACKET_TYPE_RCDATA ? Zarnitsa::rc :
              otaPkt.std.type == PACKET_TYPE_SYNC ? Zarnitsa::sync :
              otaPkt.std.type == PACKET_TYPE_DATA ? Zarnitsa::data : Zarnitsa::control, lastRcData);
#endif
    Radio.TXnb((uint8_t*)&otaPkt, false, (uint8_t*)&otaPkt, transmittingRadio);
  }
}

#if defined(ZARNITSA_SLOW_LINK)
static void nonceAdvance() // foreground catch-up only, after flash is available
#else
void ICACHE_RAM_ATTR nonceAdvance()
#endif
{
  OtaNonce++;
#if defined(ZARNITSA_AIR_CRYPTO)
  AirCrypto_NonceSync(OtaNonce);
#endif
#if defined(ZARNITSA_SLOW_LINK)
  operatorRate.expire(OtaNonce);
#endif
  const uint8_t nextNonce = OtaNonce + 1;
  const uint8_t interval = ExpressLRS_currAirRate_Modparams->FHSShopInterval;
  if (interval && nextNonce % interval == 0)
  {
#if defined(AUTO_TUNE)
    AutoTune_MaybeApply(nextNonce);
#endif
#if defined(ZARNITSA_SESSION_LINK)
    SessionLink_MaybeApply(nextNonce);
#endif
    // Keep the same sequence wrap as normal hopping, without touching SPI.
    FHSSsetCurrIndex(FHSSgetCurrIndex() + 1);
  }
}

/*
 * Called as the TOCK timer ISR when there is a CRSF connection from the handset
 */
void ICACHE_RAM_ATTR timerCallback()
{
  // Never use the handset, radio SPI, or flash-resident callbacks here.
  if (commitInProgress)
  {
#if defined(ZARNITSA_SLOW_LINK)
    if (InBindingMode)
      return; // Bind holds the nonce and frequency fixed.
    const uint8_t nonce = commitSlots.tick();
#if defined(PLATFORM_ESP32)
    // Arduino's millis() wrapper lives in flash on the supported ESP32 core.
    const uint32_t now = uint64_t(esp_timer_get_time()) / 1000ULL;
#else
    const uint32_t now = millis();
#endif
    Zarnitsa::trace.record(now, nonce, ExpressLRS_currAirRate_Modparams->interval,
                           ExpressLRS_currTlmDenom, Zarnitsa::saving, 255, -128, UINT16_MAX);
#else
    nonceAdvance();
#endif
    return;
  }

  // Sync OpenTX to this point
  if (!(OtaNonce % ExpressLRS_currAirRate_Modparams->numOfSends))
  {
    handset->JustSentRFpacket();
  }

  // Do not transmit or advance FHSS/Nonce until in disconnected/connected state
  if (connectionState == awaitingModelId)
    return;

  // Tx Antenna Diversity
  if ((OtaNonce % ExpressLRS_currAirRate_Modparams->numOfSends == 0 || // Swicth with new packet data
      OtaNonce % ExpressLRS_currAirRate_Modparams->numOfSends == ExpressLRS_currAirRate_Modparams->numOfSends / 2) && // Swicth in the middle of DVDA sends
      TelemetryRcvPhase == ttrpTransmitting) // Only switch when transmitting.  A diversity rx will send tlm back on the best antenna.  So don't switch away from it.
  {
    switchDiversityAntennas();
  }

  // Nonce advances on every timer tick
  if (!InBindingMode)
    OtaNonce++;
#if defined(ZARNITSA_AIR_CRYPTO)
  AirCrypto_NonceSync(OtaNonce);
#endif
#if defined(ZARNITSA_SLOW_LINK)
  operatorRate.expire(OtaNonce);
#endif

  // If HandleTLM has started Receive mode, TLM packet reception should begin shortly
  // Skip transmitting on this slot
  if (TelemetryRcvPhase == ttrpPreReceiveGap)
  {
#if defined(ZARNITSA_SLOW_LINK)
    traceSlot(Zarnitsa::telemetry, handset->GetRCdataLastRecv());
#endif
    TelemetryRcvPhase = ttrpExpectingTelem;
#if defined(Regulatory_Domain_EU_CE_2400)
    // Use downlink LQ for LBT success ratio instead for EU/CE reg domain
    linkStats.downlink_Link_quality = LBTSuccessCalc.getLQ();
#else
    linkStats.downlink_Link_quality = LqTQly.getLQ();
#endif
    LqTQly.inc();
    return;
  }
  else if (TelemetryRcvPhase == ttrpExpectingTelem && !LqTQly.currentIsSet())
  {
    // Indicate no telemetry packet received to the DP system
    DynamicPower_TelemetryUpdate(DYNPOWER_UPDATE_MISSED);
  }
#if defined(ZARNITSA_BASE_TLM)
  // A missed or invalid reply has no successful RX_DONE. Start a fresh
  // listen window on the control carrier before the next CCA check.
  if (TelemetryRcvPhase == ttrpExpectingTelem && !InBindingMode && !splitFrequencies() &&
      FHSSrestoreControl(Radio, LbtIsEnabled))
    LbtCcaTimerStart();
#endif
  TelemetryRcvPhase = ttrpTransmitting;

  SendRCdataToRF();
}

static void UARTdisconnected()
{
  hwTimer::stop();
  setConnectionState(noCrossfire);
#if defined(ZARNITSA_SLOW_LINK)
  handset->expireRC(handset->GetRCdataLastRecv());
  bindRequest.cancel();
  resetDownlink();
#else
  // Since not going from connected -> disconnected, set LQ=0 to make sure the handset knows we stopped TXing when it comes back
  linkStats.uplink_Link_quality = 0;
#endif
}

static void UARTconnected()
{
  webserverPreventAutoStart = true;
  rfModeLastChangedMS = millis(); // force syncspam on first packets

  auto index = adjustPacketRateForBaud(config.GetRate());
  config.SetRate(index);
  if (connectionState == noCrossfire || connectionState < MODE_STATES)
  {
    // When CRSF first connects, always go into a brief delay before
    // starting to transmit, to make sure a ModelID update isn't coming
    // right behind it
    setConnectionState(awaitingModelId);
#if defined(ZARNITSA_SLOW_LINK)
    resetDownlink();
#endif
  }
  // But start the timer to get OpenTX sync going and a ModelID update sent
  hwTimer::resume();
}

void ResetPower()
{
  // Dynamic Power starts at MinPower unless armed
  // (user may be turning up the power while flying and dropping the power may compromise the link)
  if (config.GetDynamicPower())
  {
    if (!isArmed)
    {
      // if dynamic power enabled and not armed then set to MinPower
      POWERMGNT::setPower(MinPower);
    }
    else if (POWERMGNT::currPower() < config.GetPower())
    {
      // if the new config is a higher power then set it, otherwise leave it alone
      POWERMGNT::setPower((PowerLevels_e)config.GetPower());
    }
  }
  else
  {
    POWERMGNT::setPower((PowerLevels_e)config.GetPower());
  }
  // TLM interval is set on the next SYNC packet
}

static void ChangeRadioParams()
{
  ModelUpdatePending = false;
  ResetPower(); // Call before SetRFLinkRate(). The LR1121 Radio lib can now set the correct output power in Config().
  uint8_t rate = config.GetRate();
#if defined(ZARNITSA_SLOW_LINK)
  if (ExpressLRS_currAirRate_Modparams)
    rate = modelRate.forCommit(rate, ExpressLRS_currAirRate_Modparams->index);
#endif
  SetRFLinkRate(rate);
  LbtEnableIfRequired();
}

void ModelUpdateReq()
{
#if defined(ZARNITSA_SLOW_LINK)
  if (isArmed)
    return;
#endif
  // Force synspam with the current rate parameters in case already have a connection established
  if (config.SetModelId(crsfTransmitter.modelId))
  {
#if defined(ZARNITSA_SLOW_LINK)
    pairSessionMs = millis();
    operatorRate.cancel();
    connectionHasModelMatch = false;
    // Select the startup waveform before sending any old-rate model SYNCs.
    syncSpamCounter = modelRate.startup() ? 0 : syncSpamAmount;
#else
    syncSpamCounter = syncSpamAmount;
#endif
    syncSpamCounterAfterRateChange = syncSpamAmountAfterRateChange;
    ModelUpdatePending = true;
  }

  devicesTriggerEvent(EVENT_MODEL_SELECTED);

  // Jump from awaitingModelId to transmitting to break the startup delay now
  // that the ModelID has been confirmed by the handset
  if (connectionState == awaitingModelId)
  {
    setConnectionState(disconnected);
  }
}

static void ConfigChangeCommit()
{
  // Write the uncommitted eeprom values (may block for a while)
  uint32_t changes = config.Commit();
  // Change params after the blocking finishes as a rate change will change the radio freq
  ChangeRadioParams();
#if defined(ZARNITSA_SLOW_LINK)
  // The alarm is attached by setup() on this loop's core. Hand back the
  // radio only after catching up with every hop skipped during the write.
  // Do not mask interrupts across map/session changes or the SPI transaction.
  noInterrupts();
  for (;;)
  {
    uint32_t skipped = commitSlots.take();
    if (skipped)
    {
      interrupts();
      do
      {
        nonceAdvance();
      } while (--skipped);
      retunePending = true;
      noInterrupts();
      continue; // count ticks that arrived during catch-up too
    }
    if (!retunePending)
      break;
    retunePending = false;
    const bool listen = !InBindingMode && FHSSisTelemetrySlot(OtaNonce + 1, ExpressLRS_currTlmDenom);
    const uint32_t freq = FHSSgetCurrFreq(listen && !splitFrequencies());
    TelemetryRcvPhase = listen ? ttrpPreReceiveGap : ttrpTransmitting;
    interrupts();
    Radio.SetFrequencyReg(freq, SX12XX_Radio_All, listen || LbtIsEnabled);
    if (!listen && LbtIsEnabled)
      LbtCcaTimerStart();
    noInterrupts();
  }
  commitInProgress = false;
  interrupts();
#else
  // Clear the commitInProgress flag so normal processing resumes
  commitInProgress = false;
#endif
  devicesTriggerEvent(changes);
}

static void CheckConfigChangePending()
{
#if defined(ZARNITSA_SLOW_LINK)
  // TX_DONE of the announcement releases the request. The receiver leaves
  // the old SF immediately, so waiting for a reply would deadlock at 1:2.
  const uint8_t requested = operatorRate.take(RateLinkReady(), isArmed,
      !busyTransmitting && !syncSpamCounter);
  if (requested < Zarnitsa::rateCount)
  {
    SetRFLinkRate(requested);
    if (ExpressLRS_currAirRate_Modparams->index == requested)
      config.SetRate(requested);
  }
#endif
  if (config.IsModified() || ModelUpdatePending)
  {
    // Keep transmitting sync packets until the spam counter runs out
    if (syncSpamCounter > 0 || !config.CommitReady(millis()))
      return;

#if defined(ZARNITSA_SLOW_LINK)
    // Do not spin in the main loop for a whole SF12 packet.
    noInterrupts();
    if (busyTransmitting || (TelemetryRcvPhase == ttrpExpectingTelem && !LqTQly.currentIsSet()) ||
        (isArmed && modelRate.startup() && config.GetRate() != ExpressLRS_currAirRate_Modparams->index))
    {
      interrupts();
      return;
    }
    commitSlots.reset(OtaNonce);
    commitInProgress = true;
    interrupts();
#else
    while (busyTransmitting);
    // Set the commitInProgress flag to prevent any other RF SPI traffic during the commit from RX or scheduled TX
    commitInProgress = true;
#endif
    // If telemetry expected in the next interval, the radio was in RX mode
    // and will skip sending the next packet when the timer resumes.
    // Return to normal send mode because if the skipped packet happened
    // to be on the last slot of the FHSS the skip will prevent FHSS
#if defined(ZARNITSA_SLOW_LINK)
    // If the alarm fires during the write, catch-up consumes this slot.
    // Otherwise we must still skip the reserved downlink at the next alarm.
    if (TelemetryRcvPhase == ttrpExpectingTelem)
#else
    if (TelemetryRcvPhase != ttrpTransmitting)
#endif
    {
      Radio.SetTxIdleMode();
#if defined(ZARNITSA_SLOW_LINK)
      // A quick commit can finish before the next alarm. The phase reset
      // below then bypasses the normal return from telemetry, including CCA.
      retunePending = true;
#endif
      TelemetryRcvPhase = ttrpTransmitting;
    }
    ConfigChangeCommit();
  }
}

bool ICACHE_RAM_ATTR RXdoneISR(SX12xxDriverCommon::rx_status const status)
{
#if defined(ZARNITSA_SLOW_LINK)
  // The live nonce may lag the slot clock during writes. Likewise, a
  // delayed IRQ must never reconnect a stopped or reconfigured handset.
  if (commitInProgress || InBindingMode || TelemetryRcvPhase != ttrpExpectingTelem ||
      (connectionState != connected && connectionState != disconnected))
    return false;
#endif
  // busyTransmitting is required here to prevent accidental rxdone IRQs due to interference triggering RXdoneISR.
  if (LqTQly.currentIsSet() || busyTransmitting)
  {
    return false; // Already received tlm, do not run ProcessDownlinkPacket() again.
  }

  const bool packetSuccessful = ProcessDownlinkPacket(status);
#if defined(ZARNITSA_BASE_TLM)
  // After a valid reply the remainder of this slot is available for CCA
  // on the next uplink. Never retune on a rejected packet.
  if (packetSuccessful && TelemetryRcvPhase == ttrpExpectingTelem && !InBindingMode && !splitFrequencies())
    FHSSrestoreControl(Radio, LbtIsEnabled);
#endif
  LbtCcaTimerStart();
  return packetSuccessful;
}

static void ICACHE_RAM_ATTR prepareNextSlot()
{
  if (connectionState != awaitingModelId)
  {
    const uint8_t hopInterval = ExpressLRS_currAirRate_Modparams->FHSShopInterval;
    const uint8_t nextNonce = OtaNonce + 1;

    // If TLM enabled and next packet is going to be telemetry, or in LBT mode, start listening to have a large receive window (time-wise)
    const bool nextIsTLM = FHSSisTelemetrySlot(nextNonce, ExpressLRS_currTlmDenom);
    const bool doRx = nextIsTLM || LbtIsEnabled;

    // If the next packet should be on the next FHSS frequency, do the hop
    if (!InBindingMode && hopInterval && nextNonce % hopInterval == 0)
    {
#if defined(AUTO_TUNE)
      AutoTune_MaybeApply(nextNonce);
#endif
#if defined(ZARNITSA_SESSION_LINK)
      SessionLink_MaybeApply(nextNonce);
#endif
      // Gemini mode
      // If using DualBand always set the correct frequency band to the radios.  The HighFreq/LowFreq Tx amp is set during config.
      if (splitFrequencies())
      {
        // Optimises the SPI traffic order.
        if (Radio.GetProcessingPacketRadio() == SX12XX_Radio_1)
        {
          const uint32_t freqRadio = FHSSgetNextFreq();
          Radio.SetFrequencyReg(FHSSgetGeminiFreq(), SX12XX_Radio_2, doRx);
          Radio.SetFrequencyReg(freqRadio, SX12XX_Radio_1, doRx);
        }
        else
        {
          Radio.SetFrequencyReg(FHSSgetNextFreq(), SX12XX_Radio_1, doRx);
          Radio.SetFrequencyReg(FHSSgetGeminiFreq(), SX12XX_Radio_2, doRx);
        }
      }
      else
      {
        Radio.SetFrequencyReg(FHSSgetNextFreq(nextIsTLM), SX12XX_Radio_All, doRx);
      }
    }
    else if (doRx)
    {
      Radio.RXnb();
    }

    // If TLM enabled and next packet is going to be telemetry
    if (nextIsTLM)
    {
      // The dedicated downlink slot advances both counters in timerCallback.
      TelemetryRcvPhase = ttrpPreReceiveGap;
    }
    else if (doRx)
    {
      LbtCcaTimerStart();
    }
  }
}

void ICACHE_RAM_ATTR TXdoneISR()
{
  if (!busyTransmitting)
    return; // Already finished transmission; never hop twice.
  prepareNextSlot();
#if defined(ZARNITSA_SLOW_LINK)
  if (rateInFlight < Zarnitsa::rateCount)
  {
    operatorRate.announced(rateInFlight);
    rateInFlight = Zarnitsa::rateCount;
    // Also rendezvous on the old rate if ARM cancels after the last SYNC.
    syncSpamCounterAfterRateChange = syncSpamAmountAfterRateChange;
  }
#endif
  busyTransmitting = false;
}

static void UpdateConnectDisconnectStatus()
{
  // Number of telemetry packets which can be lost in a row before going to disconnected state
  constexpr unsigned RX_LOSS_CNT = 5;
  // Must be at least 512ms and +2 to account for any rounding down and partial millis()
  const uint32_t msConnectionLostTimeout = std::max((uint32_t)512U,
    (uint32_t)ExpressLRS_currTlmDenom * ExpressLRS_currAirRate_Modparams->interval / (1000U / RX_LOSS_CNT)
    ) + 2U;
  // Capture the last before now so it will always be <= now
  const uint32_t lastTlmMillis = LastTLMpacketRecv_Ms;
  const uint32_t now = millis();
#if defined(ZARNITSA_SLOW_LINK) && defined(ZARNITSA_SESSION_LINK)
  // A missing downlink is not proof the RX stopped receiving controls.
  // Keep sending on the same sequence until the normal RX loss horizon,
  // without extending the connected indication or rate-change permission.
  const bool retain = SessionLink_IsActive() && lastTlmMillis &&
      now - lastTlmMillis <= ExpressLRS_currAirRate_RFperfParams->DisconnectTimeoutMs;
#endif
  if (lastTlmMillis && ((now - lastTlmMillis) <= msConnectionLostTimeout))
  {
    if (connectionState != connected)
    {
      DBGLN("got downlink conn");
      RxDisconnected_Ms = 0;
      setConnectionState(connected);

      apInputBuffer.flush();
      apOutputBuffer.flush();
      uartInputBuffer.flush();
    }
  }
  // If past RX_LOSS_CNT, or in awaitingModelId state for longer than DisconnectTimeoutMs, go to disconnected
  else if (connectionState == connected ||
    (connectionState == awaitingModelId && (now - rfModeLastChangedMS) > ExpressLRS_currAirRate_RFperfParams->DisconnectTimeoutMs))
  {
#if defined(ZARNITSA_SLOW_LINK) && defined(ZARNITSA_SESSION_LINK)
    setConnectionState(disconnected, retain);
#else
    setConnectionState(disconnected);
#endif
    RxDisconnected_Ms = now;
#if defined(ZARNITSA_SLOW_LINK)
    operatorRate.cancel();
    pairSessionMs = now;
    connectionHasModelMatch = false;
#else
    connectionHasModelMatch = true;
#endif
  }
#if defined(ZARNITSA_SLOW_LINK) && defined(ZARNITSA_SESSION_LINK)
  else if (connectionState == disconnected && !retain && SessionLink_IsActive())
  {
    SessionLink_OnLinkDown();
  }
#endif
}

void clearOTAQueue()
{
    otaConnector.resetOutputQueue();
}

void SetSyncSpam()
{
  // Send sync spam if a UI device has requested to and the config has changed
  if (config.IsModified())
  {
    syncSpamCounter = syncSpamAmount;
    syncSpamCounterAfterRateChange = syncSpamAmountAfterRateChange;
  }
}

static void SendRxWiFiOverMSP()
{
  MSPDataPackage[0] = MSP_ELRS_SET_RX_WIFI_MODE;
  DataUlSender.SetDataToTransmit(MSPDataPackage, 1);
}

static void CheckReadyToSend()
{
  if (RxWiFiReadyToSend)
  {
    RxWiFiReadyToSend = false;
    if (!isArmed)
    {
      SendRxWiFiOverMSP();
    }
  }
}

void OnPowerGetCalibration(mspPacket_t *packet)
{
  uint8_t index = packet->readByte();
  UNUSED(index);
  int8_t values[PWR_COUNT] = {0};
  POWERMGNT::GetPowerCaliValues(values, PWR_COUNT);
  DBGLN("power get calibration value %d",  values[index]);
}

void OnPowerSetCalibration(mspPacket_t *packet)
{
  uint8_t index = packet->readByte();
  int8_t value = packet->readByte();

  if((index < 0) || (index >= PWR_COUNT))
  {
    DBGLN("calibration error index %d out of range", index);
    return;
  }
  hwTimer::stop();
  delay(20);

  int8_t values[PWR_COUNT] = {0};
  POWERMGNT::GetPowerCaliValues(values, PWR_COUNT);
  values[index] = value;
  POWERMGNT::SetPowerCaliValues(values, PWR_COUNT);
  DBGLN("power calibration done %d, %d", index, value);
  hwTimer::resume();
}

static void queueBindRequest()
{
#if defined(ZARNITSA_SLOW_LINK) && defined(ZARNITSA_AIR_CRYPTO)
  Zarnitsa::makeRestoreRequest(MSPDataPackage);
#else
  MSPDataPackage[0] = MSP_ELRS_BIND;
  memcpy(&MSPDataPackage[1], &UID[2], 4);
#endif
  BindingSendCount = 0;
  DataUlSender.ResetState();
  DataUlSender.SetDataToTransmit(MSPDataPackage, 5);
}

static void EnterBindingMode()
{
#if defined(ZARNITSA_SLOW_LINK)
  // Handset/UI callbacks only request Bind. Service it on the loop core,
  // where the slot alarm was installed. Never spin on a future TX_DONE.
  if (!bindRequest.pending())
    return;
  noInterrupts();
  const bool allowed = !isArmed && !InBindingMode && (connectionState < MODE_STATES || connectionState == noCrossfire);
  if (!bindRequest.take(allowed, !busyTransmitting && !commitInProgress))
  {
    interrupts();
    return;
  }
  hwTimer::stop();
  interrupts();
#else
  if (InBindingMode)
      return;

  // Disable the TX timer and wait for any TX to complete
  hwTimer::stop();
  while (busyTransmitting);
#endif

  queueBindRequest();

  // Binding uses the dedicated pair profile and InvertIQ.
#if defined(ZARNITSA_SESSION_LINK)
  // Leaving an active session restores its normal CRC; do that before
  // installing the bind CRC so SetRFLinkRate cannot overwrite the latter.
  SessionLink_OnLinkDown();
#endif
  OtaCrcInitializer = OTA_VERSION_ID;
  OtaNonce = 0; // Lock the OtaNonce to prevent syncspam packets
  InBindingMode = true; // Set binding mode before SetRFLinkRate() for correct IQ

  // Start attempting to bind
  // Lock the RF rate and freq while binding
  SetRFLinkRate(enumRatetoIndexSafe(RATE_BINDING));

  // Start transmitting again
  hwTimer::resume();

  DBGLN("Entered binding mode at freq = %d", Radio.currFreq);
}

static void ExitBindingMode()
{
  if (!InBindingMode)
    return;

#if defined(ZARNITSA_SLOW_LINK)
  // BindingSendCount changes before TX_DONE, not after it.
  noInterrupts();
  if (busyTransmitting)
  {
    interrupts();
    return;
  }
  hwTimer::stop();
  interrupts();
#endif
  DataUlSender.ResetState();

  // Reset CRCInit to UID-defined value
  OtaUpdateCrcInitFromUid();
  InBindingMode = false; // Clear binding mode before SetRFLinkRate() for correct IQ

  UARTconnected();

  SetRFLinkRate(config.GetRate()); //return to original rate

  DBGLN("Exiting binding mode");
}

void EnterBindingModeSafely()
{
#if defined(ZARNITSA_SLOW_LINK)
#if defined(ZARNITSA_AIR_CRYPTO)
  if (!firmwareOptions.hasUID)
    return;
#endif
  if (!isArmed && !InBindingMode)
    bindRequest.request();
#else
  EnterBindingMode();
#endif
}

void ProcessMSPPacket(uint32_t now, mspPacket_t *packet)
{
#if defined(PLATFORM_ESP32)
  // Inspect packet for ELRS specific opcodes
  if (packet->function == MSP_ELRS_FUNC)
  {
    uint8_t opcode = packet->readByte();

    CHECK_PACKET_PARSING();

    switch (opcode)
    {
    case MSP_ELRS_POWER_CALI_GET:
      OnPowerGetCalibration(packet);
      break;
    case MSP_ELRS_POWER_CALI_SET:
      OnPowerSetCalibration(packet);
      break;
    default:
      break;
    }
  }
  else if (packet->function == MSP_SET_VTX_CONFIG)
  {
    if (packet->payload[0] < 48) // Standard 48 channel VTx table size e.g. A, B, E, F, R, L
    {
      config.SetVtxBand(packet->payload[0] / 8 + 1);
      config.SetVtxChannel(packet->payload[0] % 8);
    } else
    {
      return; // Packets containing frequency in MHz are not yet supported.
    }

    VtxTriggerSend();
  }
  else if (packet->function == MSP_ELRS_BACKPACK_SET_PTR)
  {
    processPanTiltRollPacket(now, packet);
  }
  if (packet->function == MSP_ELRS_GET_BACKPACK_VERSION)
  {
    memset(backpackVersion, 0, sizeof(backpackVersion));
    memcpy(backpackVersion, packet->payload, min((size_t)packet->payloadSize, sizeof(backpackVersion)-1));
  }
#endif
}

void ParseMSPData(uint8_t *buf, uint8_t size)
{
  for (uint8_t i = 0; i < size; ++i)
  {
    if (msp.processReceivedByte(buf[i]))
    {
      ProcessMSPPacket(millis(), msp.getReceivedPacket());
      msp.markPacketReceived();
    }
  }
}

static void HandleUARTout()
{
  if (firmwareOptions.is_airport)
  {
    auto size = apOutputBuffer.size();
    if (size)
    {
      uint8_t buf[size];
      apOutputBuffer.lock();
      apOutputBuffer.popBytes(buf, size);
      apOutputBuffer.unlock();
      TxUSB->write(buf, size);
    }
  }
}

static void HandleUARTin()
{
  if (firmwareOptions.is_airport)
  {
    auto size = std::min(apInputBuffer.free(), (uint16_t)TxUSB->available());
    if (size > 0)
    {
      uint8_t buf[size];
      TxUSB->readBytes(buf, size);
      apInputBuffer.lock();
      apInputBuffer.pushBytes(buf, size);
      apInputBuffer.unlock();
    }
    return;
  }

  // USB serial input
  // If a mavlink packet is received on the USB input, automatically switch the link mode to and process as mavlink
  // Otherwise, USB serial data is processed as CRSF
  auto size = std::min(uartInputBuffer.free(), (uint16_t)TxUSB->available());
  if (size > 0)
  {
    uint8_t buf[size];
    TxUSB->readBytes(buf, size);

    // If the data is MAVLink, then auto change LinkMode and start the radio link
    // since the user might be operating the module as a standalone unit without a handset.
    if (connectionState == noCrossfire)
    {
      if (isThisAMavPacket(buf, size))
      {
        config.SetLinkMode(TX_MAVLINK_MODE);
        UARTconnected();
      }
    }
    if (config.GetLinkMode() == TX_MAVLINK_MODE)
    {
      uartInputBuffer.lock();
      uartInputBuffer.pushBytes(buf, size);
      uartInputBuffer.unlock();
    }
    else
    {
      crsfParser.processBytes(&usbConnector, buf, size);
    }
  }

  // Backpack serial input
  // Backpack will not switch modes, but will process data as mavlink if the link mode is already set to mavlink
  // Backpack serial data is ALSO always processed as backpack MSP
  if (BackpackOrLogStrm != TxUSB && BackpackOrLogStrm->available())
  {
    auto size = std::min(uartInputBuffer.free(), (uint16_t)BackpackOrLogStrm->available());
    if (size > 0)
    {
      uint8_t buf[size];
      BackpackOrLogStrm->readBytes(buf, size);

      // If the TX is in Mavlink mode, push the bytes into the fifo buffer
      if (config.GetLinkMode() == TX_MAVLINK_MODE)
      {
        uartInputBuffer.lock();
        uartInputBuffer.pushBytes(buf, size);
        uartInputBuffer.unlock();

        // The TX is in MAVLink mode and receiving data from the Backpack,
        // start the radio since the user might be operating the module as a standalone unit without a handset.
        if (connectionState == noCrossfire)
        {
          if (isThisAMavPacket(buf, size))
          {
            UARTconnected();
          }
        }
      }

      // Try to parse any MSP packets from the Backpack
      ParseMSPData(buf, size);
    }
  }

  if (config.GetLinkMode() == TX_MAVLINK_MODE)
  {
    // Use DataUlSender for MAVLINK uplink data
    uint8_t *nextPayload = 0;
    uint8_t nextPlayloadSize = 0;
    uint16_t count = uartInputBuffer.size();
    if (count > 0 && !DataUlSender.IsActive())
    {
      count = std::min(count, (uint16_t)CRSF_PAYLOAD_SIZE_MAX);
      mavlinkSSBuffer[0] = MSP_ELRS_MAVLINK_TLM; // Used on RX to differentiate between std msp opcodes and mavlink
      mavlinkSSBuffer[1] = count;
      // Following n bytes are just raw mavlink
      uartInputBuffer.lock();
      uartInputBuffer.popBytes(mavlinkSSBuffer + CRSF_FRAME_NOT_COUNTED_BYTES, count);
      uartInputBuffer.unlock();
      nextPayload = mavlinkSSBuffer;
      nextPlayloadSize = count + CRSF_FRAME_NOT_COUNTED_BYTES;
      DataUlSender.SetDataToTransmit(nextPayload, nextPlayloadSize);
    }
  }
}

static void setupSerial()
{  /*
   * Setup the logging/backpack serial port, and the USB serial port.
   * This is always done because we need a place to send data even if there is no backpack!
   */

// Setup BackpackOrLogStrm
#if defined(PLATFORM_ESP32)
  Stream *serialPort;

  if(firmwareOptions.is_airport)
  {
    serialPort = new HardwareSerial(1);
    ((HardwareSerial *)serialPort)->begin(firmwareOptions.uart_baud, SERIAL_8N1, U0RXD_GPIO_NUM, U0TXD_GPIO_NUM);
  }
  else if (GPIO_PIN_DEBUG_RX != UNDEF_PIN && GPIO_PIN_DEBUG_TX != UNDEF_PIN)
  {
    serialPort = new HardwareSerial(2);
    ((HardwareSerial *)serialPort)->begin(BACKPACK_LOGGING_BAUD, SERIAL_8N1, GPIO_PIN_DEBUG_RX, GPIO_PIN_DEBUG_TX);
  }
  else
  {
    serialPort = new NullStream();
  }
#elif defined(PLATFORM_ESP8266)
  Stream *serialPort;
  if (GPIO_PIN_DEBUG_TX != UNDEF_PIN)
  {
    serialPort = new HardwareSerial(1);
    ((HardwareSerial*)serialPort)->begin(BACKPACK_LOGGING_BAUD, SERIAL_8N1, SERIAL_TX_ONLY, GPIO_PIN_DEBUG_TX);
  }
  else
  {
    serialPort = new NullStream();
  }
#endif
  BackpackOrLogStrm = serialPort;

// Setup TxUSB
#if defined(PLATFORM_ESP32_S3)
  // Because we have ARDUINO_USB_MODE enabled, we use USBSerial as the USB device.
  USBSerial.begin(firmwareOptions.uart_baud);
  TxUSB = &USBSerial;
#elif defined(PLATFORM_ESP32) && !defined(PLATFORM_ESP32_C3)
  if (GPIO_PIN_DEBUG_RX == U0RXD_GPIO_NUM && GPIO_PIN_DEBUG_TX == U0TXD_GPIO_NUM)
  {
    // The backpack or Airpoirt is already assigned on UART0 (pins 3, 1)
    // This is also USB on modules that use DIPs
    // Set TxUSB to BackpackOrLogStrm so that data goes to the same place
    TxUSB = BackpackOrLogStrm;
  }
  else if (GPIO_PIN_RCSIGNAL_RX == U0RXD_GPIO_NUM && GPIO_PIN_RCSIGNAL_TX == U0TXD_GPIO_NUM)
  {
    // This is an internal module, or an external module configured with a relay.  Do not setup TxUSB.
    TxUSB = new NullStream();
  }
  else
  {
    // The backpack is on a separate UART to UART0
    // Set TxUSB to UART0 default pins so that we can access TxUSB and BackpackOrLogStrm independantly
    TxUSB = new HardwareSerial(1);
    ((HardwareSerial *)TxUSB)->begin(firmwareOptions.uart_baud, SERIAL_8N1, U0RXD_GPIO_NUM, U0TXD_GPIO_NUM);
  }
#else
  TxUSB = new NullStream();
#endif
}

/**
 * Target-specific initialization code called early in setup()
 * Setup GPIOs or other hardware, config not yet loaded
 ***/
static void setupTarget()
{
#if defined(PLATFORM_ESP32)
  // arduino-espressif32 HardwareSerial's constructor for UART0 saves and attaches to GPIO 1 and 3, which
  // will reset any other use of them when begin() is actually called for UART0 by CRSFHandset/SerialIO.
  // Calling end() here, will call _uartDetachPins() on the underlying UART implementation so they won't
  // be saved later (fixed upstream, coming someday)
  Serial.end();
#endif

  if (GPIO_PIN_ANT_CTRL != UNDEF_PIN)
  {
    pinMode(GPIO_PIN_ANT_CTRL, OUTPUT);
    digitalWrite(GPIO_PIN_ANT_CTRL, diversityAntennaState);
  }

  setupSerial();
  setupTargetCommon();
}

bool setupHardwareFromOptions()
{
  if (!options_init())
  {
    // Register the WiFi with the framework
    static device_affinity_t wifi_device[] = {
        {&WIFI_device, 1}
    };
    devicesRegister(wifi_device, ARRAY_SIZE(wifi_device));
    devicesInit();

    setConnectionState(hardwareUndefined);
    return false;
  }
  return true;
}

static void setupBindingFromConfig()
{
  if (firmwareOptions.hasUID)
  {
    memcpy(UID, firmwareOptions.uid, UID_LEN);
  }
  else
  {
#if defined(PLATFORM_ESP32)
    esp_read_mac(UID, ESP_MAC_WIFI_STA);
#else
    wifi_get_macaddr(STATION_IF, UID);
#endif
  }

  OtaUpdateCrcInitFromUid();
}


static void cyclePower()
{
  // Only change power if we are running normally
  if (connectionState < MODE_STATES)
  {
    PowerLevels_e curr = POWERMGNT::currPower();
    if (curr == POWERMGNT::getMaxPower())
    {
      POWERMGNT::setPower(POWERMGNT::getMinPower());
    }
    else
    {
      POWERMGNT::incPower();
    }
  }
}

static void checkSendLinkStatsToHandset(uint32_t now)
{
  if ((now - LinkStatsLastReported_Ms) > firmwareOptions.tlm_report_interval)
  {
    // If we have gone to disconnected state, keep sending the ghost linkstats for some time
    if (RxDisconnected_Ms)
    {
      constexpr uint32_t LOST_NOTIFICATION_MAX_DELAY_MS = 3000U;
      // Delay a variable amount based on the LQ. Lower LQ, lower time before we tell the handset what's up
      uint32_t TelemetryLostCalloutDelay_Ms = map(constrain(linkStats.uplink_Link_quality, 50, 100), 50, 100, 0, LOST_NOTIFICATION_MAX_DELAY_MS);
      if (now - RxDisconnected_Ms > TelemetryLostCalloutDelay_Ms)
      {
        RxDisconnected_Ms = 0;
        linkStats.uplink_Link_quality = 0;
      }
    }

    CRSF_MK_FRAME_T(crsfLinkStatistics_t) linkStatisticsFrame;
    crsfRouter.makeLinkStatisticsPacket(&linkStatisticsFrame.h);
    // the linkStats originates from the OTA connector so we don't send it back there.
    crsfRouter.deliverMessage(&otaConnector, &linkStatisticsFrame.h);
    sendCRSFTelemetryToBackpack((uint8_t *)&linkStatisticsFrame);
    LinkStatsLastReported_Ms = now;
  }
}

#if defined(ZARNITSA_SESSION_LINK) && defined(RADIO_SX128X) && !defined(ZARNITSA_SLOW_LINK)
// Follow a session reseed on the radio: in FLRC modes the hardware sync word
// and CRC seed are derived from the active layer seed, so they must be
// reprogrammed whenever the layer switches. LoRa modes have neither.
static void ICACHE_RAM_ATTR sessionLinkRadioApply(uint32_t seed, uint16_t crcInit)
{
  if (RadioBandMod::isFLRC(ExpressLRS_currAirRate_Modparams->radio_type))
  {
    Radio.SetFlrcCrcSeedSyncWord(seed, crcInit, ExpressLRS_currAirRate_Modparams->cr);
  }
}
#endif

void setup()
{
  if (setupHardwareFromOptions())
  {
    setupTarget();
    // Register the devices with the framework
    devicesRegister(ui_devices, ARRAY_SIZE(ui_devices));
    // Initialise the devices
    devicesInit();
    DBGLN("Initialised devices");

    setupBindingFromConfig();
    FHSSrandomiseFHSSsequence(OtaGetUidSeed());
#if defined(AUTO_TUNE)
    AutoTune_Init();
#endif
#if defined(ZARNITSA_SESSION_LINK) && defined(RADIO_SX128X) && !defined(ZARNITSA_SLOW_LINK)
    SessionLink_SetRadioApplyCallback(&sessionLinkRadioApply);
#endif
#if defined(RELAY)
    Relay_Init();
#endif
#if defined(TX_POWER)
    TxPower_Init();
#endif

    Radio.RXdoneCallback = &RXdoneISR;
    Radio.TXdoneCallback = &TXdoneISR;

    crsfTransmitter.begin();
    crsfRouter.addConnector(&otaConnector);
    crsfRouter.addEndpoint(&crsfTransmitter);
    crsfRouter.addConnector(&usbConnector);
    // When a CRSF handset is detected, it will add itself to the router

    handset->registerCallbacks(UARTconnected, firmwareOptions.is_airport ? nullptr : UARTdisconnected);

    eeprom.Begin(); // Init the eeprom
    config.SetStorageProvider(&eeprom); // Pass pointer to the Config class for access to storage
    config.Load(); // Load the stored values from eeprom
    AirSecret_Load();
#if defined(ZARNITSA_SLOW_LINK) && defined(PLATFORM_ESP32)
    config.SetModelId(crsfTransmitter.modelId);
#endif

    Radio.currFreq = FHSSgetInitialFreq(); //set frequency first or an error will occur!!!
    #if defined(RADIO_SX127X)
    //Radio.currSyncWord = UID[3];
    #endif
    bool init_success;
    #if defined(USE_BLE_JOYSTICK)
    init_success = true; // No radio is attached with a joystick only module.  So we are going to fake success so that crsf, hwTimer etc are initiated below.
    #else
    if (GPIO_PIN_SCK != UNDEF_PIN)
    {
      init_success = Radio.Begin(FHSSgetMinimumFreq(), FHSSgetMaximumFreq());
    }
    else
    {
      // Assume BLE Joystick mode if no radio SCK pin
      init_success = true;
    }
    #endif

    if (!init_success)
    {
      setConnectionState(radioFailed);
    }
    else
    {
      DataDlReceiver.SetDataToReceive(CRSFinBuffer, sizeof(CRSFinBuffer));

      POWERMGNT::init();
      DynamicPower_Init();

      // Set the pkt rate, TLM ratio, and power from the stored eeprom values
      ChangeRadioParams();

      LbtCcaTimerStart();
      hwTimer::init(nullptr, timerCallback);
      setConnectionState(noCrossfire);
    }
  }
  else
  {
    // In the failure case we set the logging to the null logger so nothing crashes
    // if it decides to log something
    BackpackOrLogStrm = new NullStream();
    TxUSB = BackpackOrLogStrm;
  }

  registerButtonFunction(ACTION_BIND, EnterBindingModeSafely);
  registerButtonFunction(ACTION_INCREASE_POWER, cyclePower);

  devicesStart();

  if (firmwareOptions.is_airport)
  {
    config.SetTlm(TLM_RATIO_1_2); // Force TLM ratio of 1:2 for balanced bi-dir link
    config.SetMotionMode(0); // Ensure motion detection is off
    UARTconnected();
  }
}

void loop()
{
  uint32_t now = millis();

#if defined(ZARNITSA_SESSION_LINK)
  SessionLink_TxUpdate();
#endif

  HandleUARTout(); // Only used for non-CRSF output

  #if defined(USE_BLE_JOYSTICK)
  if (connectionState != bleJoystick && connectionState != noCrossfire) // Wait until the correct crsf baud has been found
  {
      connectionState = bleJoystick;
  }
  #endif

  if (connectionState < MODE_STATES)
  {
    UpdateConnectDisconnectStatus();
  }

  // Update UI devices
  devicesUpdate(now);

  // Not a device because it must be run on the loop core
  checkBackpackUpdate();
  checkRebootTime(now);

  executeDeferredFunction(micros());

  HandleUARTin();

#if defined(ZARNITSA_SLOW_LINK)
  EnterBindingMode();
#endif
  if (connectionState > MODE_STATES)
  {
    return;
  }

  CheckReadyToSend();
  CheckConfigChangePending();
  DynamicPower_Update(now);
#if defined(RELAY)
  Relay_Update(now);
#endif
#if defined(TX_POWER)
  TxPower_Update(now);
#endif
  VtxPitmodeSwitchUpdate();
  checkSendLinkStatsToHandset(now);

  if (DataDlReceiver.HasFinishedData())
  {
      if (CRSFinBuffer[0] == CRSF_ADDRESS_USB)
      {
        if (config.GetLinkMode() == TX_MAVLINK_MODE)
        {
          const uint8_t count = CRSFinBuffer[CRSF_TELEMETRY_LENGTH_INDEX];
          // Convert to CRSF telemetry where we can and send to handset
          convert_mavlink_to_crsf_telem(CRSF_ADDRESS_RADIO_TRANSMITTER, CRSFinBuffer, count);
          // forward raw mavlink data to USB
          TxUSB->write(CRSFinBuffer + CRSF_FRAME_NOT_COUNTED_BYTES, count);
          // And to the backpack if we have one
          if (TxUSB != BackpackOrLogStrm)
          {
            sendMAVLinkTelemetryToBackpack(CRSFinBuffer);
          }
        }
      }
      else
      {
        // Send all other tlm to CRSF router
        crsfRouter.processMessage(&otaConnector, (crsf_header_t *)CRSFinBuffer);
        sendCRSFTelemetryToBackpack(CRSFinBuffer);
      }
      DataDlReceiver.Unlock();
  }

  // only send Uplink data when binding is not active
  if (InBindingMode)
  {
#if defined(RADIO_LR1121)
    // Send half of the bind packets on the 2.4GHz domain
    if (BindingSendCount == BindingSpamAmount / 2) {
      SetRFLinkRate(enumRatetoIndexSafe(RATE_DUALBAND_BINDING));
      // Increment BindingSendCount so that SetRFLinkRate is only called once.
      BindingSendCount++;
    }
#endif
    // exit bind mode if package after some repeats
    if (BindingSendCount > BindingSpamAmount) {
      ExitBindingMode();
    }
  }
  else if (!DataUlSender.IsActive())
  {
    otaConnector.pumpSender();
  }
}
