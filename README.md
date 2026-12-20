EAS SAME Decoder / IPAWS interrupter for RadioDJ
=======================
Whenever a EAS Tone is heard by the SDR /MIC input it mutes RadioDJ and plays the EAS Alert Live. With IPAWS it checks the NOAA API for alerts for your specified area or areas and uses TTS to play the alert. Then when the alert is done playing it mutes the SDR / MIC input and unmutes RadioDJ. 

Windows C++ Emergency Alert System (EAS) audio router for RadioDJ (RadioDJ.exe),
packaged with external INI configuration, file-backed test playback, and
dual/optional samedec.exe decoding.


ARCHITECTURE
------------
* SDR / aux or mic Input (Mandatory Weather Feed):
  Routes a dedicated waveIn audio device into samedec.exe and filters decoded
  ZCZC headers for configured FIPS codes and weather event codes. You do NOT need a SDR you. DO NEED a radio of some type.
  You can use a local FM radio station or a NOAA weather radio station.

* Spectrum Input (Optional Non-Weather Feed):
  When spectrum_input_device_id is 0 or higher, launches a second samedec.exe
  pipe and routes non-weather EAS events only. Setting it to -1 disables the
  second input and thread completely.

* NWS / IPAWS Polling & Auto Weather Hold:
  Polls api.weather.gov for active alerts in nws_zones, filters for
  messageType == "Alert", deduplicates headlines, applies yield_keywords to
  yield to hardware feeds, and tracks automatic weather hold state.

* File-Backed Tests & Muting:
  Uses eas_test_audio_path and ipaws_test_audio_path for scheduled weekly tests
  and manual hotkeys (F6, F7). Missing, empty, or invalid WAV files play nothing
  (no TTS fallback and no mute).


PREREQUISITES
-------------
* OS: Windows (uses WinMM, WinINet, Core Audio COM APIs, and CreateProcessA).
* Compiler: MSVC (Visual Studio 2019/2022/2026 C++17 toolset).
* Decoder Binary: samedec.exe placed alongside HybridEasRouter.exe (or on PATH).
* Automation Target: RadioDJ.exe (or another executable set in target_process).


BUILD INSTRUCTIONS
------------------
1. Open an x64 Native Tools Command Prompt for VS.
2. From the repository root, compile src\MAIN.cpp with the required Windows libs:

   cl /EHsc /std:c++17 src\MAIN.cpp /Fe:HybridEasRouter.exe winmm.lib wininet.lib ole32.lib


CONFIGURATION (eas_config.ini)
------------------------------
Place eas_config.ini in the same directory as HybridEasRouter.exe.

[audio]
User main.exe -l OR --list-devices to get the audio device ID.


  output_device_id  =  Broadcast waveOut device index.
                           
  sdr_input_device_id   =   Primary waveIn device index for weather alerts.
  
  spectrum_input_device_id = Optional secondary waveIn device index for non-weather alerts (-1 to disable).
                           
  target_process  =  Executable name to mute/unmute during EAS playback (default: RadioDJ.exe).
                           

[eas]
  same_fips_list    =       Comma-separated FIPS codes joined with "-" in generated SAME headers. Get FIPS codes here https://www.weather.gov/nwr/Maps
                           

  sdr_match_fips      =     Comma-separated FIPS codes accepted by hardware decoders (000000 for national). Get FIPS codes here https://www.weather.gov/nwr/Maps

  originator_id      =      8-character SAME originator identifier.
  
  rwt_duration        =     4-character SAME purge/duration string for RWT (0015).
  
  alert_duration      =     4-character SAME purge/duration string for alerts (0100).
  
  eas_test_audio_path  =    Path to WAV file for EAS test playback (silent skip if missing/invalid).
  
  ipaws_test_audio_path   = Path to WAV file for IPAWS test playback (silent skip if missing/invalid).
  
  ipaws_test_url     =      Optional reference URL retained in config/struct.



Unfortunately NOAA does not publish a list or map of the NWS zone/county codes so you can Google your state and county to the the NWS zone/county codes. EX: The Public Forecast & Fire Weather Zone for Boston is MAZ015.


[ipaws]

  nws_zones       =         Comma-separated NWS zone/county codes queried from api.weather.gov.
  
  poll_interval_ms    =     Polling interval in ms for IPAWS alerts (60000).
  
  hold_poll_interval_ms  =  Polling interval in ms for auto weather hold (300000).
  
  yield_keywords      =     Case-insensitive FIPS/zone/county tokens that yield IPAWS alerts to hardware feeds.

  

[schedule]
  weekly_test_day    =      Day of week (0 = Sunday .. 6 = Saturday; 3 = Wednesday).
  
  wav_test_hour        =    Hour (0-23) for scheduled EAS WAV test.
  
  wav_test_minute     =     Minute (0-59) for scheduled EAS WAV test.
  
  tts_test_hour       =     Hour (0-23) for scheduled IPAWS test audio.
  
  tts_test_minute       =   Minute (0-59) for scheduled IPAWS test audio.

  


RUNNING & CONTROLS
------------------
1. Prepare your 44.1 kHz, 16-bit, mono PCM .wav test files (if desired).
   
2. Run HybridEasRouter.exe.
   
3. Check the TEST AUDIO VALIDATION block at startup to confirm whether
   eas_test_audio_path and ipaws_test_audio_path exist and contain payload
   past the 44-byte header.

   
4. Runtime hotkeys:
   F6  Trigger manual EAS test WAV playback.
   F7  Trigger manual IPAWS test WAV playback.
   F8  Toggle manual weather hold (ON / OFF).


TROUBLESHOOTING
---------------
* No audio during F6 or F7:
  Verify the path in eas_config.ini is not blank, is not a directory, and is
  larger than 44 bytes. The router intentionally skips playback instead of
  falling back to TTS.

* Second samedec.exe does not start:
  Confirm spectrum_input_device_id is 0 or greater and matches a valid waveIn
  index listed at startup.

* Process not muting:
  Confirm target_process matches the active .exe name in Task Manager and that
  the process has an active Core Audio render session.
