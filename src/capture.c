#include <math.h>
#include <unistd.h>
#include "models.h"
#include "capture.h"
#include "bgramapinfo.h"

/*

ISP - Ingenic Smart Platform
IMP - Ingenic Multimedia Platform

*/

extern snd_pcm_t *pcm_handle;
extern pthread_mutex_t frame_generator_mutex; 


// From https://github.com/geekman/t20-rtspd/issues/5 for the 64MB version
// extern int IMP_OSD_SetPoolSize(int newPoolSize);
// extern int IMP_Encoder_SetPoolSize(int newPoolSize0);


// Globals
int FrameSourceEnabled[5] = {0,0,0,0,0};
IMPRgnHandle osdRegion;

// The general sqlite configuration database
// sqlite3 *db;

int initialize_sensor(IMPSensorInfo *sensor_info)
{
  int ret;
  char sensor_name_buffer[SENSOR_NAME_MAX_LENGTH];
  char *sensor_name;
  size_t len;
  FILE *sensor_info_proc_file;
  
  log_info("Initializing sensor");

  // Read sensor from /proc filesystem
  // The string will look like "sensor :jxf23\n" so need to parse it
  sensor_info_proc_file = fopen("/proc/jz/sinfo/info","r");
  if (sensor_info_proc_file == NULL) {
    log_error("Error opening /proc/jz/sinfo/info");
    return -1;
  }

  if (fgets(sensor_name_buffer, SENSOR_NAME_MAX_LENGTH, sensor_info_proc_file) == NULL) {
    log_error("Error getting sensor name from /proc/jz/sinfo/info");
    fclose(sensor_info_proc_file);
    return -1;
  }
  fclose(sensor_info_proc_file);

  // Pointer to first occurance of the colon
  sensor_name = strstr(sensor_name_buffer, ":");
  if (sensor_name != NULL) {
    sensor_name = sensor_name + 1;
    len = strlen(sensor_name);
    if (len > 0 && sensor_name[len - 1] == '\n') {
      sensor_name[len - 1] = '\0';
    }
  }
  else {
    log_error("Expecting sensor name read from /proc to have a colon.");
    return -1;
  }

  log_info("Determined sensor name: %s", sensor_name);

  memset(sensor_info, 0, sizeof(IMPSensorInfo));
  snprintf(sensor_info->name, sizeof(sensor_info->name), "%s", sensor_name);
  sensor_info->cbus_type = SENSOR_CUBS_TYPE;
  snprintf(sensor_info->i2c.type, sizeof(sensor_info->i2c.type), "%s", sensor_name);
  sensor_info->i2c.addr = SENSOR_I2C_ADDR;

  log_info("IMPSensorInfo details: ");
  log_info("sensor_info->name: %s", sensor_info->name);



	ret = IMP_ISP_Open();
	if(ret < 0){
		log_error("Failed to open ISP");
		return -1;
	}
  else {
    log_info("Opened the ISP module.");
  }

	ret = IMP_ISP_AddSensor(sensor_info);
	if(ret < 0){
		log_error("Failed to register the %s sensor.", sensor_name);
		exit(-1);
	}
  else {
    log_info("Added the %s sensor.", sensor_name);
  }

	ret = IMP_ISP_EnableSensor();
	if(ret < 0){
		log_error("Failed to EnableSensor");
		return -1;
	}


	ret = IMP_System_Init();
	if(ret < 0){
		log_error("IMP_System_Init failed");
		return -1;
	}



	/* enable tuning, to debug graphics */

	ret = IMP_ISP_EnableTuning();
	if(ret < 0){
		log_error("IMP_ISP_EnableTuning failed\n");
		return -1;
	}

  ret = IMP_ISP_Tuning_SetWDRAttr(IMPISP_TUNING_OPS_MODE_DISABLE);
  if(ret < 0){
    log_error("failed to set WDR\n");
    return -1;
  }


	log_info("Sensor succesfully initialized.");

	return 0;
}



int configure_video_tuning_parameters(CameraConfig *camera_config)
{
  uint32_t fps_num = 15;
  uint32_t fps_den = 1;

  log_info("Configuring video tuning parameters");

  if (camera_config->num_framesources > 0 &&
      camera_config->frame_sources[0].frame_rate_numerator > 0 &&
      camera_config->frame_sources[0].frame_rate_denominator > 0) {
    fps_num = camera_config->frame_sources[0].frame_rate_numerator;
    fps_den = camera_config->frame_sources[0].frame_rate_denominator;
  }
  if (fps_den == 1) {
    if (fps_num < 5) fps_num = 5;
    if (fps_num > 25) fps_num = 25;
  }

  log_info("Setting sensor FPS to %u/%u", fps_num, fps_den);
  if (IMP_ISP_Tuning_SetSensorFPS(fps_num, fps_den) != 0) {
    log_warn("IMP_ISP_Tuning_SetSensorFPS(%u, %u) failed; using sensor default FPS", fps_num, fps_den);
  }

  // Sharpness
  IMP_ISP_Tuning_SetSharpness(50);

  // Image flipping
  if (camera_config->flip_vertical) {
    log_info("Flipping image vertically");
    IMP_ISP_Tuning_SetISPVflip(IMPISP_TUNING_OPS_MODE_ENABLE);
  }
  else {
    IMP_ISP_Tuning_SetISPVflip(IMPISP_TUNING_OPS_MODE_DISABLE);    
  }

  if (camera_config->flip_horizontal) {
    log_info("Flipping image horizontally");
    IMP_ISP_Tuning_SetISPHflip(IMPISP_TUNING_OPS_MODE_ENABLE);
  }
  else {
    IMP_ISP_Tuning_SetISPHflip(IMPISP_TUNING_OPS_MODE_DISABLE);    
  }

  return 0;
}

static int audio_ai_enabled = 0;
static int audio_chn_enabled = 0;
static int audio_sw_agc_enabled = 0;
static float audio_manual_gain = 1.0f;
static float audio_agc_max_gain = 12.6f;

#define AUDIOPLAY_ACTIVE_FLAG "/tmp/audioplay.active"

int audio_cleanup(void)
{
  int device_id = 1;
  int audio_channel_id = 0;

  audio_sw_agc_enabled = 0;
  audio_manual_gain = 1.0f;
  audio_agc_max_gain = 12.6f;
  if (pcm_handle != NULL) {
    snd_pcm_drop(pcm_handle);
    snd_pcm_close(pcm_handle);
    pcm_handle = NULL;
  }
  if (audio_chn_enabled) {
    IMP_AI_DisableChn(device_id, audio_channel_id);
    audio_chn_enabled = 0;
  }
  if (audio_ai_enabled) {
    IMP_AI_Disable(device_id);
    audio_ai_enabled = 0;
  }
  return 0;
}

int initialize_audio(int audio_gain, int audio_agc_max)
{
  int ret;
  int device_id = 1;
  int audio_channel_id = 0;
  int hw_gain;
  int sw_vol;
  int actual_gain = -1;
  int actual_vol = -1;

  IMPAudioIOAttr audio_settings;
  IMPAudioIChnParam audio_channel_params;

  snd_pcm_hw_params_t *pcm_hw_params;
  unsigned int sample_rate = AUDIO_SAMPLE_RATE_HZ;
  unsigned int audio_channels = 1;
  snd_pcm_uframes_t period_size = AUDIO_NUM_PER_FRM;
  snd_pcm_uframes_t buffer_size = AUDIO_NUM_PER_FRM * 8;

  log_info("Initializing audio settings (%u Hz, mono, 16-bit)", sample_rate);

  memset(&audio_settings, 0, sizeof(audio_settings));
  audio_settings.samplerate = AUDIO_SAMPLE_RATE_16000;
  audio_settings.bitwidth = AUDIO_BIT_WIDTH_16;
  audio_settings.soundmode = AUDIO_SOUND_MODE_MONO;
  audio_settings.frmNum = 30;
  audio_settings.numPerFrm = AUDIO_NUM_PER_FRM;
  audio_settings.chnCnt = 1;

  ret = IMP_AI_SetPubAttr(device_id, &audio_settings);
  if (ret < 0) {
    log_error("Error in setting attributes for audio input: %d", ret);
    return -1;
  }

  log_info("Sample rate: %d", audio_settings.samplerate);
  log_info("Bit width: %d", audio_settings.bitwidth);
  log_info("Sound mode: %d", audio_settings.soundmode);
  log_info("Max frames to cache: %d", audio_settings.frmNum);
  log_info("Samples per frame: %d", audio_settings.numPerFrm);

  ret = IMP_AI_Enable(device_id);
  if (ret != 0) {
    log_error("Error enabling the audio device: %d", device_id);
    return -1;
  }
  audio_ai_enabled = 1;

  memset(&audio_channel_params, 0, sizeof(audio_channel_params));
  audio_channel_params.usrFrmDepth = 20;

  ret = IMP_AI_SetChnParam(device_id, audio_channel_id, &audio_channel_params);
  if (ret != 0) {
    log_error("Error setting the audio channel parameters for device %d", device_id);
    audio_cleanup();
    return -1;
  }

  ret = IMP_AI_EnableChn(device_id, audio_channel_id);
  if (ret != 0) {
    log_error("Error enabling audio channel");
    audio_cleanup();
    return -1;
  }
  audio_chn_enabled = 1;

  /*
   * Configure hardware mic PGA gain (0..31, where 12=0dB on top of the T10/T20
   * codec's fixed +20dB analog BST) and keep libimp sw_vol at 60 (0dB unity):
   *   - libimp never applies HPF on audio input, so sw_vol > 60 or hw_gain > 22
   *     amplifies ADC DC bias / analog self-noise.
   *   - Keep hw_gain in the clean low-noise range (16 for auto, 12..22 manual),
   *     keep libimp sw_vol=60, strip DC offset first in userspace, then apply
   *     clean post-DC digital gain (up to 40x/+32dB) or adaptive-gate RMS AGC
   *     (up to 45x/+33dB) with soft-knee limiting.
   *
   *   audio_gain < 0    : Auto mode (hw_gain=16, libimp 0dB, adaptive-gate SW AGC)
   *   audio_gain == 0   : Muted
   *   audio_gain 1..100 : Manual (hw_gain 12..22, userspace digital 2x..40x / +6..+32dB)
   */
  if (audio_agc_max < 1) audio_agc_max = 1;
  if (audio_agc_max > 100) audio_agc_max = 100;
  /* Exponential ceiling: 25%->7.1x (+17dB), 50%->12.6x (+22dB), 75%->22.5x (+27dB), 100%->40x (+32dB) */
  audio_agc_max_gain = 4.0f * powf(10.0f, (float)audio_agc_max / 100.0f);

  if (audio_gain < 0) {
    audio_sw_agc_enabled = 1;
    audio_manual_gain = 1.0f;
    hw_gain = 16;
    sw_vol = 60;
  } else {
    audio_sw_agc_enabled = 0;
    if (audio_gain > 100) audio_gain = 100;
    if (audio_gain == 0) {
      audio_manual_gain = 0.0f;
      hw_gain = 0;
      sw_vol = -30;
    } else {
      hw_gain = 12 + (audio_gain * 10) / 100;
      sw_vol = 60;
      audio_manual_gain = 2.0f * powf(20.0f, (float)audio_gain / 100.0f);
    }
  }

  if (IMP_AI_SetGain(device_id, audio_channel_id, hw_gain) != 0) {
    log_warn("IMP_AI_SetGain(%d) failed; continuing with default gain", hw_gain);
  }
  if (IMP_AI_SetVol(device_id, audio_channel_id, sw_vol) != 0) {
    log_warn("IMP_AI_SetVol(%d) failed; continuing with default volume", sw_vol);
  }
  IMP_AI_GetGain(device_id, audio_channel_id, &actual_gain);
  IMP_AI_GetVol(device_id, audio_channel_id, &actual_vol);

  log_info("Audio level: mode=%s, hw_gain=%d/31 (actual=%d), sw_vol=%d/120 (actual=%d), digital_gain=%.2fx, agc_max=%.2fx (%d%%)",
           audio_sw_agc_enabled ? "auto(SW-AGC)" : "manual",
           hw_gain, actual_gain, sw_vol, actual_vol,
           audio_manual_gain, audio_agc_max_gain, audio_agc_max);

  /* Open explicit ALSA loopback playback substream 0 (paired with capture hw:0,1,0) */
  ret = snd_pcm_open(&pcm_handle, "hw:0,0,0", SND_PCM_STREAM_PLAYBACK, 0);
  if (ret < 0) {
    log_error("Error opening ALSA PCM loopback device hw:0,0,0: %s", snd_strerror(ret));
    pcm_handle = NULL;
    audio_cleanup();
    return -1;
  }

  snd_pcm_hw_params_alloca(&pcm_hw_params);
  if ((ret = snd_pcm_hw_params_any(pcm_handle, pcm_hw_params)) < 0 ||
      (ret = snd_pcm_hw_params_set_access(pcm_handle, pcm_hw_params, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0 ||
      (ret = snd_pcm_hw_params_set_format(pcm_handle, pcm_hw_params, SND_PCM_FORMAT_S16_LE)) < 0 ||
      (ret = snd_pcm_hw_params_set_channels(pcm_handle, pcm_hw_params, audio_channels)) < 0 ||
      (ret = snd_pcm_hw_params_set_rate_near(pcm_handle, pcm_hw_params, &sample_rate, 0)) < 0) {
    log_error("ERROR: Failed to configure ALSA hw params: %s", snd_strerror(ret));
    audio_cleanup();
    return -1;
  }

  snd_pcm_hw_params_set_period_size_near(pcm_handle, pcm_hw_params, &period_size, 0);
  snd_pcm_hw_params_set_buffer_size_near(pcm_handle, pcm_hw_params, &buffer_size);

  if ((ret = snd_pcm_hw_params(pcm_handle, pcm_hw_params)) < 0) {
    log_error("ERROR: Can't apply ALSA hardware parameters: %s", snd_strerror(ret));
    audio_cleanup();
    return -1;
  }

  if ((ret = snd_pcm_prepare(pcm_handle)) < 0) {
    log_error("ERROR: Can't prepare ALSA PCM device: %s", snd_strerror(ret));
    audio_cleanup();
    return -1;
  }

  snd_pcm_hw_params_get_channels(pcm_hw_params, &audio_channels);
  snd_pcm_hw_params_get_rate(pcm_hw_params, &sample_rate, 0);
  log_info("PCM name: %s, state: %s, channels: %u, rate: %u Hz, period: %lu, buffer: %lu",
           snd_pcm_name(pcm_handle),
           snd_pcm_state_name(snd_pcm_state(pcm_handle)),
           audio_channels, sample_rate,
           (unsigned long)period_size, (unsigned long)buffer_size);

  log_info("Audio initialization complete");
  return 0;
}


int create_encoding_group(int group_id)
{
  // One group only supports one resolution, and different resolutions
  // need to start a new group. A Group supports both H264 and JPEG
  // capture formats

  int ret;

  ret = IMP_Encoder_CreateGroup(group_id);
  if (ret < 0) {
    log_warn("IMP_Encoder_CreateGroup(%d) error. Can be ignored if already created.", group_id);
    return -1;
  }
  else {
    log_info("Created encoding group %d", group_id);
  }

  return 0;
}



int setup_encoding_engine(FrameSource* frame_source, EncoderSetting *encoder_setting)
{
  int ret;
  IMPEncoderAttr *enc_attr;
  IMPEncoderRcAttr *rc_attr;
  IMPEncoderCHNAttr channel_attr;

  memset(&channel_attr, 0, sizeof(IMPEncoderCHNAttr));
  enc_attr = &channel_attr.encAttr;

  if (strcmp(encoder_setting->payload_type, "PT_H264") == 0) {
    enc_attr->enType = PT_H264;
  }
  else if(strcmp(encoder_setting->payload_type, "PT_JPEG") == 0) {
    enc_attr->enType = PT_JPEG;
  }
  else {
    log_error("Unknown payload type: %s", encoder_setting->payload_type);
    return -1;
  }

  enc_attr->bufSize = encoder_setting->buffer_size;
  enc_attr->profile = encoder_setting->profile;
  enc_attr->picWidth = frame_source->pic_width;
  enc_attr->picHeight = frame_source->pic_height;
  rc_attr = &channel_attr.rcAttr;

  if (strcmp(encoder_setting->mode, "ENC_RC_MODE_H264VBR") == 0) {
    rc_attr->rcMode = ENC_RC_MODE_H264VBR;
  }
  else if (strcmp(encoder_setting->mode, "MJPEG") == 0) {
    rc_attr->rcMode = 0;
  }
  else {
    log_error("Unknown encoding mode: %s", encoder_setting->mode);
  }


  rc_attr->attrH264Vbr.outFrmRate.frmRateNum = encoder_setting->frame_rate_numerator;
  rc_attr->attrH264Vbr.outFrmRate.frmRateDen = encoder_setting->frame_rate_denominator;
  rc_attr->attrH264Vbr.maxGop = encoder_setting->max_group_of_pictures;
  rc_attr->attrH264Vbr.maxQp = encoder_setting->max_qp;
  rc_attr->attrH264Vbr.minQp = encoder_setting->min_qp;

  rc_attr->attrH264Vbr.staticTime = 1;
  rc_attr->attrH264Vbr.maxBitRate = 500;
  rc_attr->attrH264Vbr.changePos = 50;


  rc_attr->attrH264Vbr.FrmQPStep = encoder_setting->frame_qp_step;
  rc_attr->attrH264Vbr.GOPQPStep = encoder_setting->gop_qp_step;
  rc_attr->attrH264FrmUsed.enable = 1;


  log_info("Encoder channel attributes for channel %d", encoder_setting->channel);
  print_encoder_channel_attributes(&channel_attr);


  ret = IMP_Encoder_CreateChn(encoder_setting->channel, &channel_attr);
  if (ret < 0) {
    log_error("Error creating encoder channel %d", encoder_setting->channel);      
    return -1;
  }

  log_info("Created encoder channel %d", encoder_setting->channel);

  ret = IMP_Encoder_RegisterChn(encoder_setting->group, encoder_setting->channel);
  if (ret < 0) {
    log_error("IMP_Encoder_RegisterChn error.");
    return -1;
  }
  log_info("IMP_Encoder_RegisterChn(Group [%d], Channel [%d])", encoder_setting->group, encoder_setting->channel);

  return 0;

}

void print_channel_attributes(IMPFSChnAttr *attr)
{
  char buffer[1024];  
  snprintf(buffer, sizeof(buffer), "IMPFSChnAttr: \n"
                   "picWidth: %d\n"
                   "picHeight: %d\n"
                   "outFrmRateNum: %d\n"
                   "outFrmRateDen: %d\n"
                   "nrVBs: %d\n",
                    attr->picWidth,
                    attr->picHeight,
                    attr->outFrmRateNum,
                    attr->outFrmRateDen,
                    attr->nrVBs
                    );
  log_info("%s", buffer);
}


void print_encoder_channel_attributes(IMPEncoderCHNAttr *attr)
{
  IMPEncoderAttr *enc_attr;
  IMPEncoderRcAttr *rc_attr;  
  char buffer[4096];
  char payload_type[32];

  enc_attr = &attr->encAttr;
  rc_attr = &attr->rcAttr;


  switch(enc_attr->enType) {
    case PT_H264:
      strcpy(payload_type, "PT_H264");
      break;
    case PT_JPEG:
      strcpy(payload_type, "PT_JPEG");
      break;
    default:
      strcpy(payload_type, "ERROR_UNKNOWN");
  }

  snprintf(buffer, sizeof(buffer), "IMPEncoderCHNAttr: \n"
                   "payload_type: %s\n"
                   "bufSize: %u\n"
                   "profile: %u\n"
                   "picWidth: %u\n"
                   "picHeight: %u\n"
                   "attrH264Vbr.outFrmRate.frmRateNum: %u\n"
                   "attrH264Vbr.outFrmRate.frmRateDen: %u\n"
                   "attrH264Vbr.maxGop: %u\n"
                   "attrH264Vbr.maxQp: %u\n"
                   "attrH264Vbr.minQp: %u\n"
                   "attrH264Vbr.staticTime: %u\n"
                   "attrH264Vbr.maxBitRate: %u\n"
                   "attrH264Vbr.changePos: %u\n"
                   "attrH264Vbr.FrmQPStep: %u\n"
                   "attrH264Vbr.GOPQPStep: %u\n",
                    payload_type,
                    enc_attr->bufSize,
                    enc_attr->profile,
                    enc_attr->picWidth,
                    enc_attr->picHeight,
                    rc_attr->attrH264Vbr.outFrmRate.frmRateNum,
                    rc_attr->attrH264Vbr.outFrmRate.frmRateDen,
                    rc_attr->attrH264Vbr.maxGop,
                    rc_attr->attrH264Vbr.maxQp,
                    rc_attr->attrH264Vbr.minQp,
                    rc_attr->attrH264Vbr.staticTime,
                    rc_attr->attrH264Vbr.maxBitRate,
                    rc_attr->attrH264Vbr.changePos,
                    rc_attr->attrH264Vbr.FrmQPStep,
                    rc_attr->attrH264Vbr.GOPQPStep
                    );
  log_info("%s", buffer);
}


void print_stream_settings(StreamSettings *stream_settings)
{
  char buffer[1024];  
  snprintf(buffer, sizeof(buffer), "Stream settings: \n"
                   "name: %s\n"
                   "enabled: %d\n"
                   "pic_width: %d\n"
                   "pic_height: %d\n"
                   "statistics_interval: %d\n"
                   "max_bitrate: %d\n"
                   "change_pos: %d\n"
                   "group: %d\n",
                    stream_settings->name,
                    stream_settings->enabled,
                    stream_settings->pic_width,
                    stream_settings->pic_height,
                    stream_settings->statistics_interval,
                    stream_settings->max_bitrate,
                    stream_settings->change_pos,
                    stream_settings->group
                    );
  log_info("%s", buffer);
}



int initialize_osd(CameraConfig *camera_config)
{
  int ret = 0;
  int osdGroupNumber = 0;
  int osdLoc = camera_config->timestamp_location;
  int frameWidth = SENSOR_WIDTH;
  int frameHeight = SENSOR_HEIGHT;
  int osdWidth = 20 * OSD_REGION_WIDTH;

  if (camera_config->num_framesources > 0 &&
      camera_config->frame_sources[0].pic_width > 0 &&
      camera_config->frame_sources[0].pic_height > 0) {
    frameWidth = camera_config->frame_sources[0].pic_width;
    frameHeight = camera_config->frame_sources[0].pic_height;
  }
  
  // From https://github.com/geekman/t20-rtspd/issues/5 for the 64MB version
  // IMP_OSD_SetPoolSize(0x64000);
  // IMP_Encoder_SetPoolSize(0x100000);

  log_info("Initializing on screen display (%dx%d)", frameWidth, frameHeight);

  osdRegion = IMP_OSD_CreateRgn(NULL);
  if (osdRegion < 0 ) {
    log_error("IMP_OSD_CreateRgn failed");
    return -1;
  }

  ret = IMP_OSD_RegisterRgn(osdRegion, 0, NULL);
  if (ret < 0) {
    log_error("IMP_OSD_RegisterRgn failed");
    return -1;
  }

  IMPOSDRgnAttr rAttrFont;
  memset(&rAttrFont, 0, sizeof(IMPOSDRgnAttr));
  rAttrFont.type = OSD_REG_PIC;
  switch(osdLoc) {
    case 1: //top right
      rAttrFont.rect.p1.x = frameWidth - 10;
      rAttrFont.rect.p0.x = rAttrFont.rect.p1.x - osdWidth + 1;
      rAttrFont.rect.p0.y = 10;
      rAttrFont.rect.p1.y = rAttrFont.rect.p0.y + OSD_REGION_HEIGHT - 1;
      break;
    case 2: //bottom left
      rAttrFont.rect.p0.x = 10;
      rAttrFont.rect.p1.x = rAttrFont.rect.p0.x + osdWidth - 1;
      rAttrFont.rect.p1.y = frameHeight - 10;
      rAttrFont.rect.p0.y = rAttrFont.rect.p1.y - OSD_REGION_HEIGHT + 1;
      break;
    case 3: //bottom right
      rAttrFont.rect.p1.x = frameWidth - 10;
      rAttrFont.rect.p0.x = rAttrFont.rect.p1.x - osdWidth + 1;
      rAttrFont.rect.p1.y = frameHeight - 10;
      rAttrFont.rect.p0.y = rAttrFont.rect.p1.y - OSD_REGION_HEIGHT + 1;
      break;
    default: //top left
      rAttrFont.rect.p0.x = 10;
      rAttrFont.rect.p0.y = 10;
      rAttrFont.rect.p1.x = rAttrFont.rect.p0.x + osdWidth - 1;   //p0 is start, and p1 is p0+width(or height)-1
      rAttrFont.rect.p1.y = rAttrFont.rect.p0.y + OSD_REGION_HEIGHT - 1;
      break;
  }
  rAttrFont.fmt = PIX_FMT_BGRA;
  rAttrFont.data.picData.pData = NULL;

  ret = IMP_OSD_SetRgnAttr(osdRegion, &rAttrFont);
  if (ret < 0) {
    log_error("IMP_OSD_SetRgnAttr failed");
    return -1;
  }

  ret = IMP_OSD_Start(osdGroupNumber);
  if (ret < 0) {
    log_error("IMP_OSD_Start failed");
    return -1;
  }

  return 0;
}

// This is the entrypoint for the timestamp OSD thread
void *timestamp_osd_entry_start(void *timestamp_osd_thread_params)
{
  int ret;

  CameraConfig *camera_config = (CameraConfig *)timestamp_osd_thread_params;

  /*generate time*/
  char DateStr[40];
  char DateStrPrev[40];
  time_t currTime;
  struct tm *currDate;
  unsigned i = 0, j = 0;
  void *dateData = NULL;
  uint32_t *timeStampData;

  IMPOSDRgnAttrData rAttrData;

  if (initialize_osd(camera_config) < 0) {
    log_error("Failed to initialize OSD.");
    return NULL;
  }

  int groupNumber = 0;

  if (camera_config->show_timestamp <= 0) {
    log_info("On screen timestamps not configured.");
    return NULL;
  }
  
  /* bgramapinfo.h only contains digits, '-', ' ', and ':' (19 chars fits in 20-char OSD buffer) */
  const char* DateFormat = "%Y-%m-%d %H:%M:%S";
  if (camera_config->timestamp_24h <= 0) {
    DateFormat = "%Y-%m-%d %I:%M:%S";
  }

  ret = IMP_OSD_ShowRgn(osdRegion, groupNumber, 1);
  if( ret < 0) {
    log_error("IMP_OSD_ShowRgn failed");
    return NULL;
  }

  timeStampData = calloc(20 * OSD_REGION_HEIGHT * OSD_REGION_WIDTH, sizeof(uint32_t));
  if (timeStampData == NULL) {
    log_error("Failed to allocate timeStampData buffer");
    return NULL;
  }

  memset(DateStrPrev, 0, sizeof(DateStrPrev));
  while(!sigint_received) {
      int penpos_t = 0;
      int fontadv = gBgramap[0].width;
      int changed = 0;

      check_log_rotate();

      time(&currTime);
      currDate = localtime(&currTime);
      memset(DateStr, 0, sizeof(DateStr));
      strftime(DateStr, sizeof(DateStr), DateFormat, currDate);
      for (i = 0; i < 20; i++) {
        // Data only needs update if changed
        if (DateStr[i] != DateStrPrev[i]) {
          switch(DateStr[i]) {
            case '0' ... '9':
              dateData = (void *)gBgramap[DateStr[i] - '0'].pdata;
              break;
            case '-':
              dateData = (void *)gBgramap[10].pdata;
              break;
            case ':':
              dateData = (void *)gBgramap[12].pdata;
              break;
            case ' ':
            default:
              dateData = (void *)gBgramap[11].pdata;
              break;
          }

          for (j = 0; j < OSD_REGION_HEIGHT; j++) {
            memcpy((void *)((uint32_t *)timeStampData + j*20*OSD_REGION_WIDTH + penpos_t),
                (void *)((uint32_t *)dateData + j*fontadv), fontadv*4);
          }
          changed = 1;
        }
        penpos_t += fontadv;
        DateStrPrev[i] = DateStr[i];
      }
      // Only update osdRegion if changed
      if (changed != 0) {
        rAttrData.picData.pData = timeStampData;
        IMP_OSD_UpdateRgnAttrData(osdRegion, &rAttrData);
      }
      sleep(1);
  }

  free(timeStampData);

  return NULL;

}


static inline short audio_soft_limit(float val)
{
  const float knee = 24000.0f;
  const float headroom = 8767.0f; /* 32767 - 24000 */
  if (val > knee) {
    float ex = val - knee;
    val = knee + headroom * (ex / (ex + headroom));
  } else if (val < -knee) {
    float ex = -val - knee;
    val = -(knee + headroom * (ex / (ex + headroom)));
  }
  if (val > 32767.0f) val = 32767.0f;
  else if (val < -32767.0f) val = -32767.0f;
  return (short)val;
}

// This is the entrypoint for the audio thread
void *audio_thread_entry_start(void *audio_thread_params)
{
  int ret;
  int audio_device_id = 1;
  int audio_channel_id = 0;
  IMPAudioFrame audio_frame;
  int num_samples;
  short pcm_audio_data[1920 * 2];
  float work_buf[1920 * 2];
  float dc_prev_x = 0.0f;
  float dc_prev_y = 0.0f;
  int dc_initialized = 0;
  float agc_gain = 2.0f;
  float noise_est = 12.0f;
  int noise_initialized = 0;
  int hold_frames = 0;
  int speech_frames = 0;
  int playback_mute_hold = 0;
  float mute_env = 1.0f; /* 1.0 = unmuted, 0.0 = muted during speaker playback */

  (void)audio_thread_params;

  while (!sigint_received) {
    if (pcm_handle == NULL) {
      break;
    }

    ret = IMP_AI_PollingFrame(audio_device_id, audio_channel_id, 1000);
    if (ret < 0) {
      log_warn("Timeout polling for audio frame; retrying");
      continue;
    }

    ret = IMP_AI_GetFrame(audio_device_id, audio_channel_id, &audio_frame, BLOCK);
    if (ret < 0) {
      log_error("Error getting audio frame data: %d", ret);
      continue;
    }

    if (audio_frame.len <= 0 || (size_t)audio_frame.len > sizeof(pcm_audio_data)) {
      log_error("Invalid audio frame length %d (buffer size %zu)", audio_frame.len, sizeof(pcm_audio_data));
      IMP_AI_ReleaseFrame(audio_device_id, audio_channel_id, &audio_frame);
      continue;
    }

    num_samples = audio_frame.len / (int)sizeof(short);
    memcpy(pcm_audio_data, (void *)audio_frame.virAddr, (size_t)audio_frame.len);

    ret = IMP_AI_ReleaseFrame(audio_device_id, audio_channel_id, &audio_frame);
    if (ret != 0) {
      log_error("Error releasing audio frame: %d", ret);
    }

    if (num_samples > 0) {
      /*
       * Stage 1: 1st-order DC-blocking high-pass filter (~20 Hz @ 16 kHz)
       * Removes the T20 analog ADC DC bias before any digital gain or AGC.
       */
      const float r = 0.992f;
      double sum_sq = 0.0;
      float peak = 0.0f;

      if (!dc_initialized) {
        dc_prev_x = (float)pcm_audio_data[0];
        dc_prev_y = 0.0f;
        dc_initialized = 1;
      }

      for (int i = 0; i < num_samples; i++) {
        float x = (float)pcm_audio_data[i];
        float y = x - dc_prev_x + r * dc_prev_y;
        dc_prev_x = x;
        dc_prev_y = y;
        work_buf[i] = y;
        float a = y < 0.0f ? -y : y;
        if (a > peak) peak = a;
        sum_sq += (double)y * (double)y;
      }

      /*
       * Half-duplex speaker playback mute (2-way radio mode):
       * When /tmp/audioplay.active exists, smoothly mute mic output and hold
       * for ~800 ms (20 frames) after playback stops so buffered IMP AI frames
       * and room reverb from the internal speaker cannot leak into RTSP.
       */
      if (access(AUDIOPLAY_ACTIVE_FLAG, F_OK) == 0) {
        playback_mute_hold = 20;
      } else if (playback_mute_hold > 0) {
        playback_mute_hold--;
      }
      int speaker_muted = (playback_mute_hold > 0);
      float target_mute_env = speaker_muted ? 0.0f : 1.0f;
      float prev_mute_env = mute_env;
      mute_env = target_mute_env;

      /* Stage 2: Impulse-safe adaptive-gate RMS AGC (auto) or fixed manual gain + soft limiter */
      if (audio_sw_agc_enabled) {
        const float target_rms = 4200.0f;
        const float target_peak = 14000.0f;
        const float min_gain = 0.5f;
        const float max_gain = audio_agc_max_gain;
        const float idle_gain = 2.0f;
        float prev_gain = agc_gain;

        if (!speaker_muted) {
          float rms = sqrtf((float)(sum_sq / (double)num_samples));

          if (!noise_initialized) {
            noise_est = rms;
            if (noise_est < 4.0f) noise_est = 4.0f;
            if (noise_est > 150.0f) noise_est = 150.0f;
            noise_initialized = 1;
          } else if (rms < noise_est) {
            noise_est += 0.10f * (rms - noise_est);
          } else if (rms < noise_est * 1.8f) {
            noise_est += 0.005f * (rms - noise_est);
          }
          if (noise_est < 4.0f) noise_est = 4.0f;
          if (noise_est > 150.0f) noise_est = 150.0f;

          float gate_thresh = noise_est * 2.4f;
          if (gate_thresh < 22.0f) gate_thresh = 22.0f;

          /* High crest factor (peak / rms > 4.5) indicates percussive clicks/typing, not speech */
          int is_impulsive = (rms > 0.0f && (peak / rms) > 4.5f);

          if (rms > gate_thresh) {
            float desired_gain = target_rms / rms;
            if (desired_gain > max_gain) desired_gain = max_gain;
            if (desired_gain < min_gain) desired_gain = min_gain;
            if (peak > 0.0f && peak * desired_gain > target_peak) {
              desired_gain = target_peak / peak;
              if (desired_gain < min_gain) desired_gain = min_gain;
            }

            if (desired_gain < agc_gain) {
              /* Fast downward gain reduction prevents loud sounds/clicks from overdriving */
              agc_gain += 0.40f * (desired_gain - agc_gain);
              hold_frames = 12;
            } else if (!is_impulsive) {
              /* Require >= 3 consecutive sustained frames (~120 ms) before ramping gain up */
              if (speech_frames < 10) speech_frames++;
              if (speech_frames >= 3) {
                agc_gain += 0.06f * (desired_gain - agc_gain);
                hold_frames = 15; /* ~0.60 s hold between words */
              }
            } else {
              /* Short percussive noise (keyboard/clicks): do not ratchet gain upward */
              speech_frames = 0;
            }
          } else if (hold_frames > 0) {
            hold_frames--;
            speech_frames = 0;
          } else {
            /* Gently duck gain during silence to keep background hiss quiet */
            speech_frames = 0;
            agc_gain += 0.05f * (idle_gain - agc_gain);
          }

          if (agc_gain > max_gain) agc_gain = max_gain;
          if (agc_gain < min_gain) agc_gain = min_gain;

          /* Immediate peak protection if current gain would heavily overdrive */
          if (peak > 0.0f && peak * agc_gain > 30000.0f) {
            agc_gain = 30000.0f / peak;
          }
        } else {
          speech_frames = 0;
        }

        float gain_step = (agc_gain - prev_gain) / (float)num_samples;
        float env_step = (mute_env - prev_mute_env) / (float)num_samples;
        float g = prev_gain;
        float env = prev_mute_env;
        for (int i = 0; i < num_samples; i++) {
          pcm_audio_data[i] = audio_soft_limit(work_buf[i] * g * env);
          g += gain_step;
          env += env_step;
        }
      } else {
        float g = audio_manual_gain;
        float env_step = (mute_env - prev_mute_env) / (float)num_samples;
        float env = prev_mute_env;
        for (int i = 0; i < num_samples; i++) {
          pcm_audio_data[i] = audio_soft_limit(work_buf[i] * g * env);
          env += env_step;
        }
      }
    }

    /* Write all samples to ALSA loopback, recovering cleanly from xruns/signals */
    int offset = 0;
    int retries = 0;
    while (offset < num_samples && !sigint_received) {
      snd_pcm_sframes_t written = snd_pcm_writei(pcm_handle, pcm_audio_data + offset, (snd_pcm_uframes_t)(num_samples - offset));
      if (written > 0) {
        offset += (int)written;
        retries = 0;
      } else if (written == -EAGAIN) {
        continue;
      } else {
        int rec = snd_pcm_recover(pcm_handle, (int)written, 1);
        if (rec < 0 || ++retries > 3) {
          log_error("ALSA loopback write error: %s", snd_strerror((int)written));
          snd_pcm_prepare(pcm_handle);
          break;
        }
      }
    }
  }

  return NULL;
}




/*
int sql_camera_profile_callback(void *shared_data, int count, char **data, char **columns)
{
  int ret, rc;
  char sql[200];
  char *err_msg;
  int id;
  CameraProfile *camera_profile = (CameraProfile *)shared_data;

  AeStrategy ae_strategy;
  SceneMode scene_mode;
  ColorFxMode color_fx_mode;

  for (int i = 0; i < count; i++) {

    if (strcmp(columns[i], "ae_strategy_id") == 0) {
      if(data[i]) {
        id = strtol(data[i], NULL, 10);
        // get_ae_strategy(id, &ae_strategy);
        get_setting(id, "aestrategy", (Setting *)&ae_strategy);
        log_info("AEStrategy id: %d, name: %s, description: %s, enum_value: %d", ae_strategy.id, ae_strategy.name, ae_strategy.description, ae_strategy.enum_value);
        IMP_ISP_Tuning_SetAeStrategy(ae_strategy.enum_value);
      }
    }

    if (strcmp(columns[i], "scene_mode_id") == 0) {
      if(data[i]) {
        id = strtol(data[i], NULL, 10);
        get_setting(id, "scenemode", (Setting *)&scene_mode);
        log_info("SceneMode id: %d, name: %s, description: %s, enum_value: %d", scene_mode.id, scene_mode.name, scene_mode.description, scene_mode.enum_value);
        IMP_ISP_Tuning_SetSceneMode(scene_mode.enum_value);
      }
    }

    if (strcmp(columns[i], "color_fx_mode_id") == 0) {
      if(data[i]) {
        id = strtol(data[i], NULL, 10);
        get_setting(id, "colorfxmode", (Setting *)&color_fx_mode);
        log_info("ColorFxMode id: %d, name: %s, description: %s, enum_value: %d", color_fx_mode.id, color_fx_mode.name, color_fx_mode.description, color_fx_mode.enum_value);
        IMP_ISP_Tuning_SetColorfxMode(color_fx_mode.enum_value);
      }
    }


  }
    
  return 0;
}
*/

// This is the entrypoint for the real time configuration thread
/*
void *real_time_configuration_start(void *params)
{
  sqlite3_stmt *stmt;
  char *err_msg = 0;

  CameraProfile camera_profile;

  int rc = sqlite3_open("/config/openmiko.db", &db);

  if (rc != SQLITE_OK) {    
    log_error("Cannot open database: %s\n", sqlite3_errmsg(db));
    sqlite3_close(db);
    return NULL;
  }

  while(1) {
    char* sql =
      "SELECT ae_strategy_id, anti_flicker_attr_id, anti_fog_attr_id, color_fx_mode_id, "
      "drc_mode_id, mesh_shading_scale_id, running_mode_id, scene_mode_id, temper_mode_id, tuning_mode_id, "
      "tuning_ops_mode_id, core_awb_stats_mode_id, core_exposure_mode_id, core_exposure_unit_id, "
      "core_white_balance_mode_id from openmiko_cameraprofile limit 1";

    log_info("[ExecSQL] %s", sql);
    rc = sqlite3_exec(db, sql, sql_camera_profile_callback, &camera_profile, &err_msg);

    if (rc != SQLITE_OK) {      
      log_error("Failed to fetch data: %s\n", sqlite3_errmsg(db));
      sqlite3_close(db);
      return NULL;
    }    

    sleep(5);
  }

  sqlite3_close(db);
}
*/

// This is the entrypoint for the night vision thread
void *night_vision_entry_start(void *night_vision_thread_params)
{
  // Default to day mode
  IMPISPRunningMode ispRunningMode = IMPISP_RUNNING_MODE_DAY;
  IMPISPSceneMode ispSceneMode = IMPISP_SCENE_MODE_AUTO;
  IMPISPColorfxMode ispColorMode = IMPISP_COLORFX_MODE_AUTO;

  bool NIGHT_VISION_ENABLED = false;
  bool NIGHT_VISION_PREVIOUS_STATE = false;

  while(!sigint_received) {
    int ret;
    int nv_val = 0;
    check_log_rotate();

    // Save previous state
    NIGHT_VISION_PREVIOUS_STATE = NIGHT_VISION_ENABLED;
    // Read State file if it exists. Otherwise don't do anything.
    if (access(NIGHT_VISION_FILE, F_OK) == 0) {
      FILE *file = fopen(NIGHT_VISION_FILE, "r");
      if (file != NULL) {
        if (fscanf(file, "%d", &nv_val) == 1) {
          NIGHT_VISION_ENABLED = (nv_val != 0);
        }
        fclose(file);
      }
    }
    // Check if state has changed
    if (NIGHT_VISION_PREVIOUS_STATE != NIGHT_VISION_ENABLED) {
      if (NIGHT_VISION_ENABLED) {
        ispRunningMode = IMPISP_RUNNING_MODE_NIGHT;
        ispSceneMode = IMPISP_SCENE_MODE_NIGHT;
        ispColorMode = IMPISP_COLORFX_MODE_BW;
        log_info("Night Vision ENABLED (Value: (%d))\n", NIGHT_VISION_ENABLED);
        
      } else {
        ispRunningMode = IMPISP_RUNNING_MODE_DAY;
        ispSceneMode = IMPISP_SCENE_MODE_AUTO;
        ispColorMode = IMPISP_COLORFX_MODE_AUTO;
        log_info("Night Vision DISABLED (Value: (%d))\n", NIGHT_VISION_ENABLED);
      }
      ret = IMP_ISP_Tuning_SetISPRunningMode(ispRunningMode);
      if (ret) {
        log_error("ERROR on SetISPRunningMode!");
      }

      ret = IMP_ISP_Tuning_SetSceneMode(ispSceneMode);
      if (ret) {
        log_error("ERROR on SetSceneMode!");
      }

      ret = IMP_ISP_Tuning_SetColorfxMode(ispColorMode);
      if (ret) {
        log_error("ERROR on SetColorfxMode!");
      }
    }

    sleep(1);
  }

  return NULL;
}


// This is the entrypoint for the threads
void *produce_frames(void *encoder_thread_params_ptr)
{
  EncoderThreadParams *encoder_thread_params = encoder_thread_params_ptr;

  // Unpack the EncoderThreadParams
  EncoderSetting *encoder = encoder_thread_params->encoder;

  log_info("Starting thread for encoder");

  output_v4l2_frames(encoder);

  return NULL;
}

int output_v4l2_frames(EncoderSetting *encoder_setting)
{
  int ret;
  int stream_packets;
  int i;
  size_t total;
  char *v4l2_device_path = encoder_setting->v4l2_device_path;
  int video_width = encoder_setting->pic_width;
  int video_height = encoder_setting->pic_height;

  int frames_written = 0;
  float current_fps = 0;
  float elapsed_seconds = 0;
  struct timeval tval_before, tval_after, tval_result;

  struct v4l2_format vid_format;
  IMPEncoderStream stream;

  uint8_t *frame_buf = NULL;
  size_t frame_buf_cap = 0;

  log_info("Opening V4L2 device: %s ", v4l2_device_path);
  int v4l2_fd = open(v4l2_device_path, O_WRONLY, 0777);

  if (v4l2_fd < 0) {
    log_error("Failed to open V4L2 device: %s", v4l2_device_path);
    return -1;
  }

  memset(&vid_format, 0, sizeof(vid_format));
  vid_format.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
  vid_format.fmt.pix.width = video_width;
  vid_format.fmt.pix.height = video_height;

  if (strcmp(encoder_setting->payload_type, "PT_H264") == 0) {
    vid_format.fmt.pix.pixelformat = V4L2_PIX_FMT_H264;
    vid_format.fmt.pix.sizeimage = 0;
    vid_format.fmt.pix.field = V4L2_FIELD_NONE;
    vid_format.fmt.pix.bytesperline = 0;
    vid_format.fmt.pix.colorspace = V4L2_COLORSPACE_SRGB;
  }
  else if(strcmp(encoder_setting->payload_type, "PT_JPEG") == 0) {
    vid_format.fmt.pix.pixelformat = V4L2_PIX_FMT_JPEG;
    // TODO: Is this correct? Doc says needs to be set to maximum size of image
    vid_format.fmt.pix.sizeimage = 0; 
    vid_format.fmt.pix.field = V4L2_FIELD_NONE;
    vid_format.fmt.pix.bytesperline = 0;
    vid_format.fmt.pix.colorspace = V4L2_COLORSPACE_JPEG;
  }
  else {
    log_error("Unknown payload type: %s", encoder_setting->payload_type);
    close(v4l2_fd);
    return -1;
  }


  ret = ioctl(v4l2_fd, VIDIOC_S_FMT, &vid_format);
  if (ret < 0) {
    log_error("Unable to set V4L2 device video format: %d", ret);
    close(v4l2_fd);
    return -1;
  }

  ret = ioctl(v4l2_fd, VIDIOC_STREAMON, &vid_format.type);
  if (ret < 0) {
    log_error("Unable to perform VIDIOC_STREAMON: %d", ret);
    close(v4l2_fd);
    return -1;
  }

  log_info("V4L2 device opened and setup complete: VIDIOC_STREAMON");

  ret = IMP_Encoder_StartRecvPic(encoder_setting->channel);
  if (ret < 0) {
    log_error("IMP_Encoder_StartRecvPic(%d) failed.", encoder_setting->channel);
    close(v4l2_fd);
    return -1;
  }

  // Every set number of frames calculate out how many frames per second we are getting
  current_fps = 0;
  frames_written = 0;
  gettimeofday(&tval_before, NULL);

  while(!sigint_received) {
    // Video Frames
    if (frames_written == 200) {
      gettimeofday(&tval_after, NULL);
      timersub(&tval_after, &tval_before, &tval_result);

      elapsed_seconds = (float)tval_result.tv_sec + ((float)tval_result.tv_usec / 1000000.0f);
      if (elapsed_seconds > 0.0f) {
        current_fps = 200.0f / elapsed_seconds;
        log_info("Current FPS: %.2f / Channel %d", current_fps, encoder_setting->channel);
      }

      frames_written = 0;
      gettimeofday(&tval_before, NULL);
    }

    ret = IMP_Encoder_PollingStream(encoder_setting->channel, 1000);
    if (ret < 0) {
      log_error("Timeout while polling for stream on channel %d.", encoder_setting->channel);
      continue;
    }

    // Get H264/JPEG Stream on channel and enable a blocking call
    ret = IMP_Encoder_GetStream(encoder_setting->channel, &stream, 1);
    if (ret < 0) {
      log_error("IMP_Encoder_GetStream() failed");
      break;
    }

    stream_packets = stream.packCount;
    if (stream_packets > 0) {
      int contiguous = 1;
      total = 0;
      for (i = 0; i < stream_packets; i++) {
        if (i > 0 && stream.pack[i].virAddr != stream.pack[i - 1].virAddr + stream.pack[i - 1].length) {
          contiguous = 0;
        }
        total += stream.pack[i].length;
      }

      if (total > 0) {
        if (contiguous) {
          ret = write(v4l2_fd, (void *)stream.pack[0].virAddr, total);
        } else {
          /* Handle IMP circular ring buffer wrap by assembling packs into a contiguous buffer */
          if (total > frame_buf_cap) {
            uint8_t *new_buf = realloc(frame_buf, total);
            if (new_buf != NULL) {
              frame_buf = new_buf;
              frame_buf_cap = total;
            }
          }
          if (frame_buf != NULL && total <= frame_buf_cap) {
            size_t offset = 0;
            for (i = 0; i < stream_packets; i++) {
              memcpy(frame_buf + offset, (void *)stream.pack[i].virAddr, stream.pack[i].length);
              offset += stream.pack[i].length;
            }
            ret = write(v4l2_fd, frame_buf, total);
          } else {
            log_error("Failed to allocate %zu bytes for wrapped frame buffer", total);
          }
        }
      }
      frames_written++;
    }

    IMP_Encoder_ReleaseStream(encoder_setting->channel, &stream);
  }

  free(frame_buf);

  ret = IMP_Encoder_StopRecvPic(encoder_setting->channel);
  if (ret < 0) {
    log_error("IMP_Encoder_StopRecvPic(%d) failed", encoder_setting->channel);
    close(v4l2_fd);
    return -1;
  }

  close(v4l2_fd);
  return 0;
}

int sensor_cleanup(IMPSensorInfo *sensor_info)
{
  int ret = 0;

  log_info("Cleaning up sensor.");

  IMP_System_Exit();

  ret = IMP_ISP_DisableSensor();
  if(ret < 0){
    log_error("failed to EnableSensor");
    return -1;
  }

  ret = IMP_ISP_DelSensor(sensor_info);
  if(ret < 0){
    log_error("failed to AddSensor");
    return -1;
  }

  ret = IMP_ISP_DisableTuning();
  if(ret < 0){
    log_error("IMP_ISP_DisableTuning failed");
    return -1;
  }

  if(IMP_ISP_Close()){
    log_error("failed to open ISP");
    return -1;
  }

  log_info("Sensor cleanup success.");

  return 0;
}
