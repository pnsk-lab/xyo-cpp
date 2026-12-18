use serde::{Deserialize, Serialize};

use crate::ir::types::{EffectMask, TypeMask, ValType};

/// Typed catalog of all Scratch 3.0 standard + Pen host operations.
/// Each variant carries exact static effect, yield, and return-type metadata.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum HostOp {
    // Motion
    MotionMoveSteps,
    MotionTurnRight,
    MotionTurnLeft,
    MotionGoto,
    MotionGotoXY,
    MotionGlideTo,
    MotionGlideSecsToXY,
    MotionPointInDirection,
    MotionPointTowards,
    MotionChangeXBy,
    MotionSetX,
    MotionChangeYBy,
    MotionSetY,
    MotionIfOnEdgeBounce,
    MotionSetRotationStyle,
    MotionXPosition,
    MotionYPosition,
    MotionDirection,

    // Looks
    LooksSay,
    LooksSayForSecs,
    LooksThink,
    LooksThinkForSecs,
    LooksSwitchCostumeTo,
    LooksNextCostume,
    LooksSwitchBackdropTo,
    LooksSwitchBackdropToAndWait,
    LooksNextBackdrop,
    LooksChangeSizeBy,
    LooksSetSizeTo,
    LooksChangeEffectBy,
    LooksSetEffectTo,
    LooksClearGraphicEffects,
    LooksShow,
    LooksHide,
    LooksGotoFrontBack,
    LooksGoForwardBackwardLayers,
    LooksCostumeNumberName,
    LooksBackdropNumberName,
    LooksSize,

    // Sound
    SoundPlay,
    SoundPlayUntilDone,
    SoundStopAllSounds,
    SoundChangeEffectBy,
    SoundSetEffectTo,
    SoundClearEffects,
    SoundChangeVolumeBy,
    SoundSetVolumeTo,
    SoundVolume,

    // Event
    EventBroadcast,
    EventBroadcastAndWait,

    // Control (host-backed)
    ControlCreateCloneOf,
    ControlGetCounter,
    ControlIncrCounter,
    ControlClearCounter,

    // Sensing
    SensingTouchingObject,
    SensingTouchingColor,
    SensingColorIsTouchingColor,
    SensingDistanceTo,
    SensingAskAndWait,
    SensingAnswer,
    SensingKeyPressed,
    SensingMouseDown,
    SensingMouseX,
    SensingMouseY,
    SensingSetDragMode,
    SensingLoudness,
    SensingLoud,
    SensingTimer,
    SensingResetTimer,
    SensingOf,
    SensingCurrent,
    SensingDaysSince2000,
    SensingUsername,

    // Data UI monitors
    DataShowVariable,
    DataHideVariable,
    DataShowList,
    DataHideList,

    // Pen extension
    PenClear,
    PenStamp,
    PenDown,
    PenUp,
    PenSetColorToColor,
    PenChangeColorParamBy,
    PenSetColorParamTo,
    PenChangeSizeBy,
    PenSetSizeTo,
    PenSetHueLegacy,
    PenChangeHueLegacy,
    PenSetShadeLegacy,
    PenChangeShadeLegacy,
}

impl HostOp {
    pub const fn name(self) -> &'static str {
        match self {
            Self::MotionMoveSteps => "motion.move_steps",
            Self::MotionTurnRight => "motion.turn_right",
            Self::MotionTurnLeft => "motion.turn_left",
            Self::MotionGoto => "motion.goto",
            Self::MotionGotoXY => "motion.goto_xy",
            Self::MotionGlideTo => "motion.glide_to",
            Self::MotionGlideSecsToXY => "motion.glide_secs_to_xy",
            Self::MotionPointInDirection => "motion.point_in_direction",
            Self::MotionPointTowards => "motion.point_towards",
            Self::MotionChangeXBy => "motion.change_x_by",
            Self::MotionSetX => "motion.set_x",
            Self::MotionChangeYBy => "motion.change_y_by",
            Self::MotionSetY => "motion.set_y",
            Self::MotionIfOnEdgeBounce => "motion.if_on_edge_bounce",
            Self::MotionSetRotationStyle => "motion.set_rotation_style",
            Self::MotionXPosition => "motion.x_position",
            Self::MotionYPosition => "motion.y_position",
            Self::MotionDirection => "motion.direction",

            Self::LooksSay => "looks.say",
            Self::LooksSayForSecs => "looks.say_for_secs",
            Self::LooksThink => "looks.think",
            Self::LooksThinkForSecs => "looks.think_for_secs",
            Self::LooksSwitchCostumeTo => "looks.switch_costume_to",
            Self::LooksNextCostume => "looks.next_costume",
            Self::LooksSwitchBackdropTo => "looks.switch_backdrop_to",
            Self::LooksSwitchBackdropToAndWait => "looks.switch_backdrop_to_and_wait",
            Self::LooksNextBackdrop => "looks.next_backdrop",
            Self::LooksChangeSizeBy => "looks.change_size_by",
            Self::LooksSetSizeTo => "looks.set_size_to",
            Self::LooksChangeEffectBy => "looks.change_effect_by",
            Self::LooksSetEffectTo => "looks.set_effect_to",
            Self::LooksClearGraphicEffects => "looks.clear_graphic_effects",
            Self::LooksShow => "looks.show",
            Self::LooksHide => "looks.hide",
            Self::LooksGotoFrontBack => "looks.goto_front_back",
            Self::LooksGoForwardBackwardLayers => "looks.go_forward_backward_layers",
            Self::LooksCostumeNumberName => "looks.costume_number_name",
            Self::LooksBackdropNumberName => "looks.backdrop_number_name",
            Self::LooksSize => "looks.size",

            Self::SoundPlay => "sound.play",
            Self::SoundPlayUntilDone => "sound.play_until_done",
            Self::SoundStopAllSounds => "sound.stop_all_sounds",
            Self::SoundChangeEffectBy => "sound.change_effect_by",
            Self::SoundSetEffectTo => "sound.set_effect_to",
            Self::SoundClearEffects => "sound.clear_effects",
            Self::SoundChangeVolumeBy => "sound.change_volume_by",
            Self::SoundSetVolumeTo => "sound.set_volume_to",
            Self::SoundVolume => "sound.volume",

            Self::EventBroadcast => "event.broadcast",
            Self::EventBroadcastAndWait => "event.broadcast_and_wait",

            Self::ControlCreateCloneOf => "control.create_clone_of",
            Self::ControlGetCounter => "control.get_counter",
            Self::ControlIncrCounter => "control.incr_counter",
            Self::ControlClearCounter => "control.clear_counter",

            Self::SensingTouchingObject => "sensing.touching_object",
            Self::SensingTouchingColor => "sensing.touching_color",
            Self::SensingColorIsTouchingColor => "sensing.color_is_touching_color",
            Self::SensingDistanceTo => "sensing.distance_to",
            Self::SensingAskAndWait => "sensing.ask_and_wait",
            Self::SensingAnswer => "sensing.answer",
            Self::SensingKeyPressed => "sensing.key_pressed",
            Self::SensingMouseDown => "sensing.mouse_down",
            Self::SensingMouseX => "sensing.mouse_x",
            Self::SensingMouseY => "sensing.mouse_y",
            Self::SensingSetDragMode => "sensing.set_drag_mode",
            Self::SensingLoudness => "sensing.loudness",
            Self::SensingLoud => "sensing.loud",
            Self::SensingTimer => "sensing.timer",
            Self::SensingResetTimer => "sensing.reset_timer",
            Self::SensingOf => "sensing.of",
            Self::SensingCurrent => "sensing.current",
            Self::SensingDaysSince2000 => "sensing.days_since_2000",
            Self::SensingUsername => "sensing.username",

            Self::DataShowVariable => "data.show_variable",
            Self::DataHideVariable => "data.hide_variable",
            Self::DataShowList => "data.show_list",
            Self::DataHideList => "data.hide_list",

            Self::PenClear => "pen.clear",
            Self::PenStamp => "pen.stamp",
            Self::PenDown => "pen.down",
            Self::PenUp => "pen.up",
            Self::PenSetColorToColor => "pen.set_color_to_color",
            Self::PenChangeColorParamBy => "pen.change_color_param_by",
            Self::PenSetColorParamTo => "pen.set_color_param_to",
            Self::PenChangeSizeBy => "pen.change_size_by",
            Self::PenSetSizeTo => "pen.set_size_to",
            Self::PenSetHueLegacy => "pen.set_hue_legacy",
            Self::PenChangeHueLegacy => "pen.change_hue_legacy",
            Self::PenSetShadeLegacy => "pen.set_shade_legacy",
            Self::PenChangeShadeLegacy => "pen.change_shade_legacy",
        }
    }

    pub const fn result_type(self) -> Option<(ValType, TypeMask)> {
        match self {
            Self::MotionXPosition
            | Self::MotionYPosition
            | Self::MotionDirection
            | Self::LooksSize
            | Self::SoundVolume
            | Self::ControlGetCounter
            | Self::SensingDistanceTo
            | Self::SensingMouseX
            | Self::SensingMouseY
            | Self::SensingLoudness
            | Self::SensingTimer
            | Self::SensingCurrent
            | Self::SensingDaysSince2000 => Some((ValType::F64, TypeMask::NUMBER_REAL)),

            Self::SensingTouchingObject
            | Self::SensingTouchingColor
            | Self::SensingColorIsTouchingColor
            | Self::SensingKeyPressed
            | Self::SensingMouseDown
            | Self::SensingLoud => Some((ValType::Bool, TypeMask::BOOLEAN)),

            Self::SensingAnswer | Self::SensingUsername => Some((ValType::Str, TypeMask::STRING)),

            Self::LooksCostumeNumberName
            | Self::LooksBackdropNumberName
            | Self::SensingOf => Some((ValType::Any, TypeMask::ANY)),

            _ => None,
        }
    }

    pub const fn may_yield(self) -> bool {
        matches!(
            self,
            Self::MotionGlideTo
                | Self::MotionGlideSecsToXY
                | Self::LooksSayForSecs
                | Self::LooksThinkForSecs
                | Self::LooksSwitchBackdropToAndWait
                | Self::SoundPlayUntilDone
                | Self::EventBroadcastAndWait
                | Self::SensingAskAndWait
        )
    }

    pub const fn effects(self) -> EffectMask {
        match self {
            // Read-only host reporters
            Self::MotionXPosition
            | Self::MotionYPosition
            | Self::MotionDirection
            | Self::LooksCostumeNumberName
            | Self::LooksBackdropNumberName
            | Self::LooksSize
            | Self::SoundVolume
            | Self::ControlGetCounter
            | Self::SensingTouchingObject
            | Self::SensingTouchingColor
            | Self::SensingColorIsTouchingColor
            | Self::SensingDistanceTo
            | Self::SensingAnswer
            | Self::SensingKeyPressed
            | Self::SensingMouseDown
            | Self::SensingMouseX
            | Self::SensingMouseY
            | Self::SensingLoudness
            | Self::SensingLoud
            | Self::SensingTimer
            | Self::SensingCurrent
            | Self::SensingDaysSince2000
            | Self::SensingUsername => EffectMask::READS_HOST,

            Self::SensingOf => EffectMask(EffectMask::READS_HOST.0 | EffectMask::READS_VAR.0),

            // Spawns / thread control
            Self::EventBroadcast | Self::ControlCreateCloneOf => EffectMask::SPAWNS_OR_STOPS,
            Self::EventBroadcastAndWait | Self::LooksSwitchBackdropToAndWait => {
                EffectMask(EffectMask::SPAWNS_OR_STOPS.0 | EffectMask::MAY_YIELD.0 | EffectMask::WRITES_HOST.0)
            }

            // Yielding host statements
            Self::MotionGlideTo
            | Self::MotionGlideSecsToXY
            | Self::LooksSayForSecs
            | Self::LooksThinkForSecs
            | Self::SoundPlayUntilDone
            | Self::SensingAskAndWait => {
                EffectMask(EffectMask::WRITES_HOST.0 | EffectMask::MAY_YIELD.0)
            }

            // Non-yielding host mutations
            _ => EffectMask::WRITES_HOST,
        }
    }
}
