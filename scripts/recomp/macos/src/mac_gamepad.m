/* mac_gamepad.m -- GameController.framework pads as XInput slots. Compile with
 * -fobjc-arc.
 *
 * The game asks XInputGetCapabilities for slots 0..3 every frame and adds or
 * drops a device by the answer, so hot-plugging needs nothing but slots that
 * stay put: a pad takes the first free one and keeps it until it goes. Connect
 * and disconnect arrive on the main queue, i.e. during the event pump.
 *
 * Rumble runs on a queue of its own: starting a CoreHaptics engine takes long
 * enough to be felt as a dropped frame. */
#import <CoreHaptics/CoreHaptics.h>
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>

#include <string.h>

#include "mac_display.h"

extern void isaac_log(const char *fmt, ...);

/* One motor: a haptic engine playing one endless event, its strength steered.
 * Everything here belongs to the rumble queue. */
@interface IsaacMotor : NSObject {
    GCDeviceHaptics *_haptics;
    GCHapticsLocality _where;
    float _sharpness;
    CHHapticEngine *_engine;
    id<CHHapticPatternPlayer> _player;
    BOOL _playing, _failed;
}
- (instancetype)initWith:(GCDeviceHaptics *)h at:(GCHapticsLocality)w sharpness:(float)s;
- (void)drive:(float)strength;
@end

static dispatch_queue_t rumble_queue(void) {
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ q = dispatch_queue_create("isaac.rumble", DISPATCH_QUEUE_SERIAL); });
    return q;
}

@implementation IsaacMotor
- (instancetype)initWith:(GCDeviceHaptics *)h at:(GCHapticsLocality)w sharpness:(float)s {
    if ((self = [super init])) { _haptics = h; _where = w; _sharpness = s; }
    return self;
}
- (void)drop { _engine = nil; _player = nil; _playing = NO; }
- (BOOL)start {
    NSError *e = nil;
    _engine = [_haptics createEngineWithLocality:_where];
    _engine.playsHapticsOnly = YES;
    __weak IsaacMotor *me = self;
    _engine.stoppedHandler = ^(CHHapticEngineStoppedReason r) { dispatch_async(rumble_queue(), ^{ [me drop]; }); };
    _engine.resetHandler = ^{ dispatch_async(rumble_queue(), ^{ [me drop]; }); };
    CHHapticEvent *ev = [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous
        parameters:@[ [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity value:1.0f],
                      [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticSharpness value:_sharpness] ]
        relativeTime:0 duration:GCHapticDurationInfinite];
    CHHapticPattern *p = [[CHHapticPattern alloc] initWithEvents:@[ ev ] parameters:@[] error:&e];
    if (_engine && p && [_engine startAndReturnError:&e]) _player = [_engine createPlayerWithPattern:p error:&e];
    if (_player) return YES;
    isaac_log("[isaac][pad] no rumble: %s", e.localizedDescription.UTF8String ?: "the controller has no motors");
    [self drop];
    _failed = YES;
    return NO;
}
- (void)drive:(float)v {
    NSError *e = nil;
    if (v <= 0.0f) {
        if (_playing) [_player stopAtTime:0 error:&e];
        _playing = NO;
        return;
    }
    if (_failed || (!_player && ![self start])) return;
    if (!_playing) _playing = [_player startAtTime:0 error:&e];
    [_player sendParameters:@[ [[CHHapticDynamicParameter alloc]
                                  initWithParameterID:CHHapticDynamicParameterIDHapticIntensityControl value:v relativeTime:0] ]
                     atTime:0 error:&e];
}
@end

@interface IsaacPad : NSObject
@property (nonatomic) GCController *controller;
@property (nonatomic) NSArray<IsaacMotor *> *motors;    /* {low, high}, or one for both */
@property (nonatomic) uint32_t packet, rumble;
@property (nonatomic) NSData *last;
@end
@implementation IsaacPad
@end

static IsaacPad *g_pad[4];

static void drive(IsaacPad *p, uint32_t left, uint32_t right) {
    const uint32_t both = (left << 16) | right;
    if (p.rumble == both) return;
    p.rumble = both;
    NSArray<IsaacMotor *> *m = p.motors;
    if (!m.count) return;
    const float l = (float)left / 65535.0f, r = (float)right / 65535.0f;
    dispatch_async(rumble_queue(), ^{
        if (m.count == 1) { [m[0] drive:MAX(l, r)]; return; }
        [m[0] drive:l];
        [m[1] drive:r];
    });
}
static void connected(GCController *c) {
    GCExtendedGamepad *g = c.extendedGamepad;
    if (!g) { isaac_log("[isaac][pad] \"%s\" is not a full gamepad; ignored", c.vendorName.UTF8String ?: "?"); return; }
    for (int i = 0; i < 4; ++i) if (g_pad[i].controller == c) return;
    for (int i = 0; i < 4; ++i) {
        if (g_pad[i]) continue;
        IsaacPad *p = g_pad[i] = [IsaacPad new];
        p.controller = c;
        c.playerIndex = (GCControllerPlayerIndex)i;
        /* else macOS keeps Menu and Options for its own gestures */
        g.buttonMenu.preferredSystemGestureState = GCSystemGestureStateDisabled;
        g.buttonOptions.preferredSystemGestureState = GCSystemGestureStateDisabled;
        NSSet *at = c.haptics.supportedLocalities;
        if ([at containsObject:GCHapticsLocalityLeftHandle] && [at containsObject:GCHapticsLocalityRightHandle])
            p.motors = @[ [[IsaacMotor alloc] initWith:c.haptics at:GCHapticsLocalityLeftHandle sharpness:0.1f],
                          [[IsaacMotor alloc] initWith:c.haptics at:GCHapticsLocalityRightHandle sharpness:0.8f] ];
        else if (c.haptics)
            p.motors = @[ [[IsaacMotor alloc] initWith:c.haptics at:GCHapticsLocalityDefault sharpness:0.4f] ];
        isaac_log("[isaac][pad] \"%s\" is XInput slot %d%s", c.vendorName.UTF8String ?: "controller", i,
                  c.haptics ? "" : " (no rumble)");
        return;
    }
    isaac_log("[isaac][pad] a fifth controller is ignored");
}
static void disconnected(GCController *c) {
    for (int i = 0; i < 4; ++i) {
        if (!g_pad[i] || g_pad[i].controller != c) continue;
        drive(g_pad[i], 0, 0);
        g_pad[i] = nil;
        isaac_log("[isaac][pad] XInput slot %d is empty again", i);
    }
}
static void pads_init(void) {
    static int done;
    if (done) return;
    done = 1;
    NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
    [nc addObserverForName:GCControllerDidConnectNotification object:nil queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification *n) { connected(n.object); }];
    [nc addObserverForName:GCControllerDidDisconnectNotification object:nil queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification *n) { disconnected(n.object); }];
    for (GCController *c in GCController.controllers) connected(c);
}

static int16_t thumb(float v) { return (int16_t)(v < 0.0f ? v * 32768.0f : v * 32767.0f); }

int isaac_mac_pad_state(int slot, uint8_t out[16]) {
    if (isaac_mac_headless() || slot < 0 || slot > 3) return 0;
    @autoreleasepool {
        pads_init();
        IsaacPad *p = g_pad[slot];
        GCExtendedGamepad *g = p.controller.extendedGamepad;
        if (!g) return 0;
        const uint16_t b =
            (g.dpad.up.pressed ? 0x0001 : 0) | (g.dpad.down.pressed ? 0x0002 : 0) |
            (g.dpad.left.pressed ? 0x0004 : 0) | (g.dpad.right.pressed ? 0x0008 : 0) |
            (g.buttonMenu.pressed ? 0x0010 : 0) | (g.buttonOptions.pressed ? 0x0020 : 0) |
            (g.leftThumbstickButton.pressed ? 0x0040 : 0) | (g.rightThumbstickButton.pressed ? 0x0080 : 0) |
            (g.leftShoulder.pressed ? 0x0100 : 0) | (g.rightShoulder.pressed ? 0x0200 : 0) |
            (g.buttonA.pressed ? 0x1000 : 0) | (g.buttonB.pressed ? 0x2000 : 0) |
            (g.buttonX.pressed ? 0x4000 : 0) | (g.buttonY.pressed ? 0x8000 : 0);
        const int16_t t[4] = { thumb(g.leftThumbstick.xAxis.value), thumb(g.leftThumbstick.yAxis.value),
                               thumb(g.rightThumbstick.xAxis.value), thumb(g.rightThumbstick.yAxis.value) };
        uint8_t s[12];
        memcpy(s, &b, 2);
        s[2] = (uint8_t)(g.leftTrigger.value * 255.0f);
        s[3] = (uint8_t)(g.rightTrigger.value * 255.0f);
        memcpy(s + 4, t, 8);
        if (p.last.length != sizeof s || memcmp(p.last.bytes, s, sizeof s)) {
            p.last = [NSData dataWithBytes:s length:sizeof s];
            ++p.packet;
        }
        const uint32_t packet = p.packet;
        memcpy(out, &packet, 4);
        memcpy(out + 4, s, sizeof s);
        return 1;
    }
}
void isaac_mac_pad_rumble(int slot, uint32_t left, uint32_t right) {
    if (slot < 0 || slot > 3 || !g_pad[slot]) return;
    @autoreleasepool { drive(g_pad[slot], left & 0xFFFFu, right & 0xFFFFu); }
}
