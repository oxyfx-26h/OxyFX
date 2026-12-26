/*
 * Minimal copy of the AOSP audio effect ABI (system/audio_effect.h +
 * hardware/audio_effect.h).  Only the pieces OxyFX needs.  Layouts match
 * AOSP byte for byte; names/UUIDs follow the 8-4-4-4-12 text form.
 *
 * SPDX-License-Identifier: Apache-2.0
 * (portions derived from Android Open Source Project headers)
 */
#ifndef MYFX_HAL_H
#define MYFX_HAL_H

#include <errno.h>
#include <stdint.h>
#include <stddef.h>

#define EFFECT_STRING_LEN_MAX 64
#define EFFECT_CONTROL_API_VERSION 0x00020000u   /* 2.0 */
#define EFFECT_LIBRARY_API_VERSION 0x00030000u   /* 3.0 */
#define AUDIO_EFFECT_LIBRARY_TAG ((('A') << 24) | (('E') << 16) | (('L') << 8) | ('T'))

typedef struct {
    uint32_t timeLow;
    uint16_t timeMid;
    uint16_t timeHiAndVersion;
    uint16_t clockSeq;
    uint8_t  node[6];
} audio_uuid_t;

typedef audio_uuid_t effect_uuid_t;

typedef struct effect_descriptor_s {
    effect_uuid_t type;
    effect_uuid_t uuid;
    uint32_t apiVersion;
    uint32_t flags;
    uint16_t cpuLoad;
    uint16_t memoryUsage;
    char     name[EFFECT_STRING_LEN_MAX];
    char     implementor[EFFECT_STRING_LEN_MAX];
} effect_descriptor_t;

typedef struct audio_buffer_s {
    size_t frameCount;
    union {
        void    *raw;
        float   *f32;
        int32_t *s32;
        int16_t *s16;
        uint8_t *u8;
    };
} audio_buffer_t;

typedef int32_t (*buffer_function_t)(void *cookie, audio_buffer_t *buffer);

typedef struct buffer_provider_s {
    buffer_function_t getBuffer;
    buffer_function_t releaseBuffer;
} buffer_provider_t;

typedef struct buffer_config_s {
    audio_buffer_t    buffer;
    uint32_t          samplingRate;
    uint32_t          channels;
    buffer_provider_t bufferProvider;
    uint8_t           format;
    uint8_t           accessMode;
    uint16_t          mask;
} buffer_config_t;

typedef struct effect_config_s {
    buffer_config_t inputCfg;
    buffer_config_t outputCfg;
} effect_config_t;

typedef struct effect_param_s {
    int32_t  status;
    uint32_t psize;
    uint32_t vsize;
    char     data[];
} effect_param_t;

/* command codes (order is ABI) */
enum {
    EFFECT_CMD_INIT = 0,
    EFFECT_CMD_SET_CONFIG = 1,
    EFFECT_CMD_RESET = 2,
    EFFECT_CMD_ENABLE = 3,
    EFFECT_CMD_DISABLE = 4,
    EFFECT_CMD_SET_PARAM = 5,
    EFFECT_CMD_SET_PARAM_DEFERRED = 6,
    EFFECT_CMD_SET_PARAM_COMMIT = 7,
    EFFECT_CMD_GET_PARAM = 8,
    EFFECT_CMD_SET_DEVICE = 9,
    EFFECT_CMD_SET_VOLUME = 10,
    EFFECT_CMD_SET_AUDIO_MODE = 11,
    EFFECT_CMD_SET_CONFIG_REVERSE = 12,
    EFFECT_CMD_SET_INPUT_DEVICE = 13,
    EFFECT_CMD_GET_CONFIG = 14,
    EFFECT_CMD_GET_CONFIG_REVERSE = 15,
};

/* descriptor flags (AOSP values) */
#define EFFECT_FLAG_TYPE_MASK       0x0000000Fu
#define EFFECT_FLAG_TYPE_INSERT     0x00000000u
#define EFFECT_FLAG_TYPE_AUXILIARY  0x00000001u
#define EFFECT_FLAG_TYPE_REPLACE    0x00000002u
#define EFFECT_FLAG_TYPE_PRE_PROC   0x00000003u
#define EFFECT_FLAG_TYPE_POST_PROC  0x00000004u

#define EFFECT_FLAG_INSERT_MASK     0x000000F0u
#define EFFECT_FLAG_INSERT_ANY      0x00000000u
#define EFFECT_FLAG_INSERT_FIRST    0x00000010u
#define EFFECT_FLAG_INSERT_LAST     0x00000020u
#define EFFECT_FLAG_INSERT_EXCLUSIVE 0x00000030u

/* audio_format_t values used by the effect API */
#define MYFX_FMT_PCM_16   0x1
#define MYFX_FMT_PCM_32   0x3
#define MYFX_FMT_PCM_8_24 0x4
#define MYFX_FMT_PCM_FLOAT 0x5
#define MYFX_FMT_PCM_24_PACKED 0x6

struct effect_interface_s;
typedef struct effect_interface_s **effect_handle_t;

struct effect_interface_s {
    int32_t (*process)(effect_handle_t self, audio_buffer_t *inBuffer,
                       audio_buffer_t *outBuffer);
    int32_t (*command)(effect_handle_t self, uint32_t cmdCode, uint32_t cmdSize,
                       void *pCmdData, uint32_t *replySize, void *pReplyData);
    int32_t (*get_descriptor)(effect_handle_t self, effect_descriptor_t *pDescriptor);
    int32_t (*process_reverse)(effect_handle_t self, audio_buffer_t *inBuffer,
                               audio_buffer_t *outBuffer);
};

typedef struct audio_effect_library_s {
    uint32_t tag;
    uint32_t version;
    const char *name;
    const char *implementor;
    int32_t (*create_effect)(const effect_uuid_t *uuid, int32_t sessionId,
                             int32_t ioId, effect_handle_t *pHandle);
    int32_t (*release_effect)(effect_handle_t handle);
    int32_t (*get_descriptor)(const effect_uuid_t *uuid, effect_descriptor_t *pDescriptor);
    int32_t (*create_effect_3_1)(const effect_uuid_t *uuid, int32_t sessionId,
                                 int32_t ioId, int32_t deviceId,
                                 effect_handle_t *pHandle);
} audio_effect_library_t;

#define AUDIO_EFFECT_LIBRARY_INFO_SYM AELI

#endif /* MYFX_HAL_H */