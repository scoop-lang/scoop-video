#import "recording.h"
#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>

typedef int32_t (*SVNotify)(void *);
static char itemStatusKey;
static id<SVRecording> nextRecording;
void sv_record_next_player(id<SVRecording> recording) {
  nextRecording = recording;
}

@interface SVPlayer : NSObject <AVPlayerItemOutputPullDelegate> {
@public
  AVPlayer *av;
  AVPlayerItemVideoOutput *output;
  id<MTLDevice> device;
  id<MTLCommandQueue> queue;
  CVMetalTextureCacheRef cache;
  SVFrame *frame;
  id<SVRecording> recording;
  BOOL playing, newSample, videoEnded, seeking, tracksConfigured;
  uint64_t seekRevision;
  NSString *error;
  CFTimeInterval began;
}
- (void)start:(SVNotify)notify context:(void *)context;
- (void)wake;
- (void)close;
@end

@implementation SVPlayer {
  id _end, _failure;
  AVPlayerItem *_observedItem;
  BOOL _observingStatus;
  SVNotify _notify;
  void *_context;
}
- (void)wake {
  if (_notify)
    _notify(_context);
}
- (void)outputMediaDataWillChange:(AVPlayerItemOutput *)sender {
  (void)sender;
  [self wake];
}
- (void)observeValueForKeyPath:(NSString *)keyPath
                      ofObject:(id)object
                        change:(NSDictionary *)change
                       context:(void *)context {
  if (context != &itemStatusKey) {
    [super observeValueForKeyPath:keyPath
                         ofObject:object
                           change:change
                          context:context];
    return;
  }
  AVPlayerItem *item = object;
  if (item.status == AVPlayerItemStatusFailed) {
    NSString *message =
        item.error.localizedDescription ?: @"Could not open the video";
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self->_notify) {
        self->error = message;
        self->playing = NO;
        [self->av pause];
        [self wake];
      }
    });
  }
}
- (void)start:(SVNotify)notify context:(void *)context {
  _notify = notify;
  _context = context;
  [output setDelegate:self queue:dispatch_get_main_queue()];
  [output requestNotificationOfMediaDataChangeWithAdvanceInterval:0.0];
  _observedItem = av.currentItem;
  [_observedItem addObserver:self
                  forKeyPath:@"status"
                     options:NSKeyValueObservingOptionInitial |
                             NSKeyValueObservingOptionNew
                     context:&itemStatusKey];
  _observingStatus = YES;
  __weak SVPlayer *weak = self;
  _end = [NSNotificationCenter.defaultCenter
      addObserverForName:AVPlayerItemDidPlayToEndTimeNotification
                  object:_observedItem
                   queue:NSOperationQueue.mainQueue
              usingBlock:^(NSNotification *note) {
                (void)note;
                SVPlayer *p = weak;
                if (p) {
                  p->videoEnded = YES;
                  [p->av pause];
                  [p wake];
                }
              }];
  _failure = [NSNotificationCenter.defaultCenter
      addObserverForName:AVPlayerItemFailedToPlayToEndTimeNotification
                  object:_observedItem
                   queue:NSOperationQueue.mainQueue
              usingBlock:^(NSNotification *note) {
                SVPlayer *p = weak;
                if (p) {
                  p->error =
                      [note.userInfo[AVPlayerItemFailedToPlayToEndTimeErrorKey]
                          localizedDescription]
                          ?: @"Playback failed";
                  p->playing = NO;
                  [p->av pause];
                  [p wake];
                }
              }];
}
- (void)close {
  _notify = NULL;
  ++seekRevision;
  [output setDelegate:nil queue:NULL];
  if (_end)
    [NSNotificationCenter.defaultCenter removeObserver:_end];
  if (_failure)
    [NSNotificationCenter.defaultCenter removeObserver:_failure];
  _end = nil;
  _failure = nil;
  if (_observingStatus) {
    [_observedItem removeObserver:self
                       forKeyPath:@"status"
                          context:&itemStatusKey];
    _observingStatus = NO;
  }
  _observedItem = nil;
  [av pause];
  [recording close];
  if (cache) {
    CFRelease(cache);
    cache = NULL;
  }
}
@end

void *sv_open(void *dev, void *cmd, const char *path, SVNotify notify,
              void *context) {
  @autoreleasepool {
    SVPlayer *p = [SVPlayer new];
    p->recording = nextRecording;
    nextRecording = nil;
    @try {
      NSURL *url = [NSURL fileURLWithFileSystemRepresentation:path
                                                  isDirectory:NO
                                                relativeToURL:nil];
      p->device = (__bridge id<MTLDevice>)dev;
      p->queue = (__bridge id<MTLCommandQueue>)cmd;
      if (CVMetalTextureCacheCreate(NULL, NULL, p->device, NULL, &p->cache) !=
          kCVReturnSuccess) {
        p->error = @"Could not create the video texture cache";
      } else {
        p->output = [[AVPlayerItemVideoOutput alloc] initWithOutputSettings:@{
          (id)kCVPixelBufferPixelFormatTypeKey :
              @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
          (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
          (id)kCVPixelBufferMetalCompatibilityKey : @YES
        }];
        p->output.suppressesPlayerRendering = YES;
        AVPlayerItem *item = [AVPlayerItem playerItemWithURL:url];
        item.preferredForwardBufferDuration = 5.0;
        [item addOutput:p->output];
        p->av = [AVPlayer playerWithPlayerItem:item];
        p->av.muted = YES;
        [p->recording attach:p->av queue:p->queue];
        p->av.automaticallyWaitsToMinimizeStalling = NO;
        [p start:notify context:context];
      }
    } @catch (NSException *exception) {
      p->error = exception.reason ?: @"Could not open the system video decoder";
    }
    return (__bridge_retained void *)p;
  }
}

void sv_close(void *ref) {
  SVPlayer *p = (__bridge_transfer SVPlayer *)ref;
  [p close];
}

int64_t sv_duration_frames(void *ref) {
  AVPlayerItem *item = ((__bridge SVPlayer *)ref)->av.currentItem;
  CMTime duration = item.duration;
  CMTime end = item.forwardPlaybackEndTime;
  if (CMTIME_IS_NUMERIC(end) && CMTIME_IS_NUMERIC(duration) &&
      CMTimeCompare(end, duration) < 0)
    duration = end;
  CMTime time = CMTimeConvertScale(duration, 48000,
                                   kCMTimeRoundingMethod_RoundHalfAwayFromZero);
  return CMTIME_IS_NUMERIC(time) ? time.value : -1;
}

static void requestTime(SVPlayer *p, CMTime target, bool playing, bool seek) {
  p->playing = playing;
  if (p->error)
    return;
  @try {
    if (seek) {
      p->videoEnded = NO;
      p->seeking = YES;
      uint64_t revision = ++p->seekRevision;
      __weak SVPlayer *weak = p;
      [p->av pause];
      [p->av seekToTime:target
            toleranceBefore:kCMTimeZero
             toleranceAfter:kCMTimeZero
          completionHandler:^(BOOL finished) {
            dispatch_async(dispatch_get_main_queue(), ^{
              SVPlayer *current = weak;
              if (current && current->seekRevision == revision) {
                current->seeking = NO;
                if (!finished)
                  current->error = @"System video seek did not complete";
                [current wake];
              }
            });
          }];
    }
    AVPlayerItem *item = p->av.currentItem;
    if (p->seeking || item.status != AVPlayerItemStatusReadyToPlay)
      return;
    if (!p->tracksConfigured) {
      // ReadyToPlay may mean only audio is playable (e.g. some hev1 files).
      // Report this to the consumer before the audio clock runs ahead.
      BOOL video = NO;
      for (AVPlayerItemTrack *track in item.tracks) {
        if ([track.assetTrack.mediaType isEqualToString:AVMediaTypeVideo] &&
            track.enabled && track.assetTrack.decodable)
          video = YES;
        // Muting alone leaves AVPlayer processing audio alongside scoop.audio.
        if ([track.assetTrack.mediaType isEqualToString:AVMediaTypeAudio])
          track.enabled = NO;
      }
      if (!video) {
        p->error = @"AVFoundation found no decodable video track";
        return;
      }
      p->tracksConfigured = YES;
    }
    float rate = playing && !p->videoEnded ? 1 : 0;
    double current = CMTimeGetSeconds(p->av.currentTime);
    // PCM consumption advances in blocks. Keep a steady rate between anchors.
    if (!isfinite(current) || fabs(CMTimeGetSeconds(target) - current) > 0.04 ||
        p->av.rate != rate) {
      [p->av setRate:rate
                time:target
          atHostTime:CMClockGetTime(CMClockGetHostTimeClock())];
    }
  } @catch (NSException *exception) {
    p->error = exception.reason ?: @"System video time request failed";
    p->playing = NO;
  }
}

double sv_frame_time(void *ref) {
  SVFrame *frame = ((__bridge SVPlayer *)ref)->frame;
  return frame ? CMTimeGetSeconds(frame.pts) : 0;
}
int32_t sv_video_ended(void *ref) {
  return ((__bridge SVPlayer *)ref)->videoEnded;
}
const char *sv_error(void *ref) {
  return ((__bridge SVPlayer *)ref)->error.UTF8String;
}

// The imported images independently retain each frame's IOSurface owner.
int32_t sv_begin(void *ref, int64_t frame, bool playing, bool seek) {
  SVPlayer *p = (__bridge SVPlayer *)ref;
  CMTime target = CMTimeMake(frame, 48000);
  requestTime(p, target, playing, seek);
  p->began = CACurrentMediaTime();
  p->newSample = NO;
  if (p->error)
    return -1;
  if (p->seeking)
    return 0;
  @try {
    // Immediately after a re-anchor the output's host-time mapping can still
    // lead the audio clock by seconds. Pull on the requested media timeline.
    if (![p->output hasNewPixelBufferForItemTime:target])
      return 0;
    CMTime pts = kCMTimeInvalid;
    CVPixelBufferRef b = [p->output copyPixelBufferForItemTime:target
                                            itemTimeForDisplay:&pts];
    if (!b)
      return 0;
    SVFrame *next;
    @try {
      next = [[SVFrame alloc] initWithBuffer:b cache:p->cache device:p->device];
    } @finally {
      CVPixelBufferRelease(b);
    }
    if (!next || !CMTIME_IS_NUMERIC(pts)) {
      p->error = @"Expected progressive BT.709 video-range NV12 and two views "
                 @"of its IOSurface";
      return -1;
    }
    next.pts = pts;
    p->frame = next;
    p->newSample = YES;
    p->error = [p->recording sample:next];
    return p->error ? -1 : 1;
  } @catch (NSException *exception) {
    p->error = exception.reason ?: @"System video frame request failed";
    return -1;
  }
}

SVPlanes sv_planes(void *ref) {
  SVFrame *frame = ((__bridge SVPlayer *)ref)->frame;
  return frame ? frame.planes : (SVPlanes){0};
}
void sv_complete(void *ref, bool accepted) {
  SVPlayer *p = (__bridge SVPlayer *)ref;
  [p->recording complete:p->frame
                hostTime:p->began
                accepted:accepted
                 playing:p->playing
               newSample:p->newSample];
}
