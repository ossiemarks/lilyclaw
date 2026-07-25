#pragma once

/* Bridge between CSI motion detection and the agent loop.
 *
 * Call csi_alert_motion_fire() from csi_motion.c every time the motion
 * detector decides an event has actually occurred (after hysteresis and
 * the existing alert-interval gate). This module applies its own LLM
 * cooldown on top — sustained motion will not flood the LLM. */

void csi_alert_motion_fire(float delta, float baseline, float threshold_mult);
