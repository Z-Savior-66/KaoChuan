#ifndef JANUS_GAMEPAD_H
#define JANUS_GAMEPAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define GP_BASE_BYTES 56u
#define GP_SECOND_COUNT 10u
#define GP_SECOND_INPUTS GP_BASE_BYTES
#define GP_GAIN_EXT (GP_SECOND_INPUTS+GP_SECOND_COUNT)
#define GP_ADS_EXT (GP_GAIN_EXT+1u)
#define GP_DEADZONE_EXT (GP_GAIN_EXT+2u)
#define GP_RETURN_EXT (GP_GAIN_EXT+3u)
#define GP_LEFT_LIMIT (GP_GAIN_EXT+4u)
#define GP_RIGHT_LIMIT (GP_LEFT_LIMIT+1u)
#define GP_RANDOM_ENABLED (GP_LEFT_LIMIT+2u)
#define GP_RANDOM_MIN (GP_LEFT_LIMIT+3u)
#define GP_RANDOM_MAX (GP_LEFT_LIMIT+4u)
#define GP_MOUSE_SMOOTH (GP_LEFT_LIMIT+5u)
#define GP_LEGACY_CONFIG_BYTES (GP_LEFT_LIMIT+6u)
#define GP_RESPONSE_BYTES 12u
#define GP_SWITCHED_RESPONSE GP_LEGACY_CONFIG_BYTES
#define GP_RESPONSE_CONFIG_BYTES (GP_LEGACY_CONFIG_BYTES+GP_RESPONSE_BYTES)
#define GP_SWITCH_INPUTS GP_RESPONSE_CONFIG_BYTES
#define GP_EXTRA_SWITCH_COUNT 7u
#define GP_REAL_INPUT_POLICY (GP_SWITCH_INPUTS+GP_EXTRA_SWITCH_COUNT)
#define GP_INPUT_EXTENSION_BYTES (GP_EXTRA_SWITCH_COUNT+1u)
#define GP_INPUT_CONFIG_BYTES (GP_RESPONSE_CONFIG_BYTES+GP_INPUT_EXTENSION_BYTES)
#define GP_SWAP_DELAY GP_INPUT_CONFIG_BYTES
#define GP_UNIFORM_DELAY_CONFIG_BYTES (GP_INPUT_CONFIG_BYTES+2u)
#define GP_SWAP_DELAY_COUNT (GP_EXTRA_SWITCH_COUNT+1u)
#define GP_SWAP_DELAY_BYTES (2u*GP_SWAP_DELAY_COUNT)
#define GP_DELAY_CONFIG_BYTES (GP_INPUT_CONFIG_BYTES+GP_SWAP_DELAY_BYTES)
#define GP_CONTROLS GP_DELAY_CONFIG_BYTES
#define GP_X_SECOND (GP_KEYS+18u) /* Existing X second input stays in the legacy profile. */
#define GP_X_THIRD GP_CONTROLS
#define GP_FORCE_NORMAL (GP_CONTROLS+1u)
#define GP_FORCE_SWAPPED (GP_CONTROLS+2u)
#define GP_CONTROLS_BYTES 3u
#define GP_CONFIG_BYTES (GP_CONTROLS+GP_CONTROLS_BYTES)
enum { GPR_GAIN=0,GPR_ADS=3,GPR_DEADZONE=6,GPR_RETURN=7,GPR_CURVE=9,GPR_FLAGS=10,GPR_SMOOTH=11 };
/* API 9 packs bounded fields and omits the fixed catalog tag: 63 + SEQ. */
#define GP_WIRE_BYTES (GP_BASE_BYTES+GP_SECOND_COUNT-3u)
#define GP_REPORT_BYTES 20u
#define GP_SCHEMA 1u
enum { GP_SCHEMA_OFF,GP_MODEL_LO,GP_MODEL_HI,GP_CURVE,GP_FLAGS,GP_DEADZONE,
 GP_GAIN_LO,GP_GAIN_HI,GP_ADS_LO,GP_ADS_HI,GP_RETURN_MS,GP_WALK_PERCENT,
 GP_WALK_KEY,GP_FORWARD,GP_BACKWARD,GP_LEFT,GP_RIGHT,GP_KEYS=17,GP_MOUSE=37,GP_WHEEL=42,
 GP_SWAP_KEY=48,GP_SWAP_MOUSE=49,GP_MOUSE_STICK=50,
 GP_RIGHT_INPUTS=51,GP_AXIS_SCHEMA=55,GP_Y_THIRD=GP_KEYS+11 };
enum {GP_INPUT_MOUSE_LEFT=0xE8,GP_INPUT_WHEEL_UP=0xED,GP_INPUT_WHEEL_DOWN=0xEE,
 GP_INPUT_MOUSE_UP=0xF0,GP_INPUT_MOUSE_DOWN=0xF1,GP_INPUT_MOUSE_MOVE_LEFT=0xF2,GP_INPUT_MOUSE_MOVE_RIGHT=0xF3};
typedef struct { uint16_t vid,pid;uint8_t protocol;const char *brand,*model; } gp_profile_t;
typedef struct { int32_t dx,dy;int16_t wheel;uint8_t mouse,modifiers,keys[6],switch_from_physical,switch_down;const uint8_t *real_gamepad;uint8_t force_down; } gp_input_t;
typedef struct {
 int16_t rx,ry;uint32_t moved_ms;uint8_t swapped,swap_held;
 uint32_t swap_started_ms;uint16_t swap_delay_ms;uint8_t swap_pending,swap_target,swap_source;
 int32_t mouse_dx[15],mouse_dy[15];uint32_t mouse_tick;uint8_t mouse_started,mouse_index;
 uint32_t random;uint8_t limit_active[2],random_limit[2];
} gp_mapper_t;
/* API 7/8 base profiles decode with the ten optional API 9 inputs unbound. */
uint8_t gp_required_api(const uint8_t config[GP_CONFIG_BYTES]);
uint32_t gp_parameter(const uint8_t config[GP_CONFIG_BYTES],unsigned parameter);
void gp_set_parameter(uint8_t config[GP_CONFIG_BYTES],unsigned parameter,uint32_t value);
uint32_t gp_response_parameter(const uint8_t response[GP_RESPONSE_BYTES],unsigned field);
void gp_response_set_parameter(uint8_t response[GP_RESPONSE_BYTES],unsigned field,uint32_t value);
uint8_t gp_response_valid(const uint8_t response[GP_RESPONSE_BYTES]);
void gp_response_get(const uint8_t config[GP_CONFIG_BYTES],uint8_t switched,uint8_t response[GP_RESPONSE_BYTES]);
uint8_t gp_response_set(uint8_t config[GP_CONFIG_BYTES],uint8_t switched,const uint8_t response[GP_RESPONSE_BYTES]);
int gp_second_offset(unsigned action);
uint16_t gp_encode(const uint8_t config[GP_CONFIG_BYTES],uint8_t *wire,uint8_t extended);
uint8_t gp_decode(const uint8_t *data,uint16_t length,uint8_t config[GP_CONFIG_BYTES]);
/* Upgrade legacy stick bindings without changing custom input assignments. */
void gp_upgrade(uint8_t config[GP_CONFIG_BYTES]);
uint8_t gp_input_extension_valid(const uint8_t *extension);
uint8_t gp_controls_valid(const uint8_t *controls);
uint8_t gp_force_layout_mask(const uint8_t config[GP_CONFIG_BYTES],const gp_input_t *physical);
uint8_t gp_switch_delays_valid(const uint8_t *delays);
uint8_t gp_switch_mask(const uint8_t config[GP_CONFIG_BYTES],const gp_input_t *physical);
uint8_t gp_switch_pressed(const uint8_t config[GP_CONFIG_BYTES],const gp_input_t *physical);
uint16_t gp_profile_count(void);
const gp_profile_t *gp_profile(uint16_t id);
uint16_t gp_model_id(const uint8_t config[GP_CONFIG_BYTES]);
void gp_defaults(uint8_t config[GP_CONFIG_BYTES]);
uint8_t gp_valid(const uint8_t *config,uint16_t length);
void gp_map(gp_mapper_t *mapper,const uint8_t config[GP_CONFIG_BYTES],const gp_input_t *input,
 uint32_t now_ms,uint8_t report[GP_REPORT_BYTES]);
void gp_merge_real(uint8_t report[GP_REPORT_BYTES],const uint8_t physical[GP_REPORT_BYTES],uint8_t policy);
void gp_neutral(uint8_t report[GP_REPORT_BYTES]);
void gp_descriptors(uint16_t model,uint8_t device[18],uint8_t config[49]);
/* PC-only XUSB-compatible control responses; never implements console authentication. */
uint16_t gp_control(const uint8_t setup[8],uint8_t *data,uint16_t capacity);
#ifdef __cplusplus
}
#endif
#endif
