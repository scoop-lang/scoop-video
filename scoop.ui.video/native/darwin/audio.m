#import "audio.h"
#import <AVFoundation/AVFoundation.h>

enum { SVSampleRate = 48000, SVFrameBytes = 2 * sizeof(float) };

// Only the serial worker touches AVAssetReader. A short lock publishes one
// sample buffer; no decoder work or application callback runs under that lock.
@interface SVAudio : NSObject
- (instancetype)initWithURL:(NSURL *)url;
- (int32_t)status;
- (const char *)error;
- (void)start:(int64_t)frame;
- (void)stop;
- (SVAudioBlock)read:(float *)samples capacity:(int32_t)capacity;
- (void)close;
@end

@implementation SVAudio {
  AVURLAsset *_asset;
  NSArray<AVAssetTrack *> *_tracks;
  NSLock *_lock;
  dispatch_queue_t _queue;
  uint64_t _generation;
  BOOL _closed, _eof;
  int32_t _status;
  NSString *_error;
  NSData *_samples;
  NSUInteger _offset;
  int64_t _frame;
  AVAssetReader *_reader;
  AVAssetReaderAudioMixOutput *_output;
  BOOL _checkedFormat;
}
- (instancetype)initWithURL:(NSURL *)url {
  self = [super init];
  if (self) {
    _asset = [AVURLAsset URLAssetWithURL:url options:nil];
    _lock = [NSLock new];
    _queue = dispatch_queue_create("scoop.video.audio", DISPATCH_QUEUE_SERIAL);
    [_asset loadTracksWithMediaType:AVMediaTypeAudio
                  completionHandler:^(NSArray<AVAssetTrack *> *tracks,
                                      NSError *error) {
                    [self->_lock lock];
                    if (!self->_closed) {
                      if (error) {
                        self->_error = error.localizedDescription;
                        self->_status = -1;
                      } else {
                        // Alternate language selection is outside the current
                        // component API. Decode only the first audio track.
                        self->_tracks =
                            tracks.count ? @[ tracks.firstObject ] : @[];
                        self->_status = tracks.count ? 1 : 2;
                      }
                    }
                    [self->_lock unlock];
                  }];
  }
  return self;
}
- (int32_t)status {
  [_lock lock];
  int32_t status = _status;
  [_lock unlock];
  return status;
}
- (const char *)error {
  [_lock lock];
  const char *message = _error.UTF8String;
  [_lock unlock];
  return message;
}
- (BOOL)current:(uint64_t)generation {
  [_lock lock];
  BOOL current = !_closed && generation == _generation;
  [_lock unlock];
  return current;
}
- (void)fail:(NSString *)message generation:(uint64_t)generation {
  [_lock lock];
  if (!_closed && generation == _generation) {
    _error = message;
    _status = -1;
  }
  [_lock unlock];
}
- (void)cancelReader {
  [_reader cancelReading];
  _reader = nil;
  _output = nil;
}
- (void)next:(uint64_t)generation {
  @autoreleasepool {
    if (![self current:generation])
      return;
    CMSampleBufferRef sample = NULL;
    @try {
      sample = [_output copyNextSampleBuffer];
      if (!sample) {
        if (_reader.status == AVAssetReaderStatusFailed) {
          [self fail:_reader.error.localizedDescription
                         ?: @"Audio decode failed"
              generation:generation];
        } else {
          [_lock lock];
          if (!_closed && generation == _generation)
            _eof = YES;
          [_lock unlock];
        }
        return;
      }
      NSString *problem = nil;
      if (!_checkedFormat) {
        const AudioStreamBasicDescription *format =
            CMAudioFormatDescriptionGetStreamBasicDescription(
                CMSampleBufferGetFormatDescription(sample));
        if (!format || format->mFormatID != kAudioFormatLinearPCM ||
            format->mSampleRate != SVSampleRate ||
            format->mChannelsPerFrame != 2 || format->mBitsPerChannel != 32 ||
            format->mBytesPerFrame != SVFrameBytes ||
            !(format->mFormatFlags & kAudioFormatFlagIsFloat) ||
            (format->mFormatFlags &
             (kAudioFormatFlagIsNonInterleaved | kAudioFormatFlagIsBigEndian)))
          problem = @"Expected interleaved 48 kHz stereo float32 audio";
        _checkedFormat = YES;
      }
      CMTime time = CMTimeConvertScale(
          CMSampleBufferGetPresentationTimeStamp(sample), SVSampleRate,
          kCMTimeRoundingMethod_RoundHalfAwayFromZero);
      CMItemCount frames = CMSampleBufferGetNumSamples(sample);
      CMBlockBufferRef buffer = CMSampleBufferGetDataBuffer(sample);
      if (!problem &&
          (!CMTIME_IS_NUMERIC(time) || frames <= 0 ||
           (uint64_t)frames > SIZE_MAX / SVFrameBytes || !buffer ||
           CMBlockBufferGetDataLength(buffer) != (size_t)frames * SVFrameBytes))
        problem = @"Invalid decoded audio sample buffer";
      NSMutableData *data = nil;
      if (!problem) {
        data = [NSMutableData dataWithLength:(NSUInteger)frames * SVFrameBytes];
        if (CMBlockBufferCopyDataBytes(buffer, 0, data.length,
                                       data.mutableBytes) !=
            kCMBlockBufferNoErr)
          problem = @"Could not copy decoded audio samples";
      }
      CFRelease(sample);
      sample = NULL;
      if (problem) {
        [self fail:problem generation:generation];
        return;
      }
      [_lock lock];
      if (!_closed && generation == _generation) {
        _samples = data;
        _offset = 0;
        _frame = time.value;
      }
      [_lock unlock];
    } @catch (NSException *exception) {
      [self fail:exception.reason ?: @"Audio decode failed"
          generation:generation];
    } @finally {
      if (sample)
        CFRelease(sample);
    }
  }
}
- (void)start:(int64_t)frame {
  [_lock lock];
  if (_closed || _status != 1) {
    [_lock unlock];
    return;
  }
  uint64_t generation = ++_generation;
  NSArray<AVAssetTrack *> *tracks = _tracks;
  _samples = nil;
  _offset = 0;
  _eof = NO;
  [_lock unlock];
  dispatch_async(_queue, ^{
    @autoreleasepool {
      [self cancelReader];
      if (![self current:generation])
        return;
      @try {
        NSError *error = nil;
        self->_reader = [[AVAssetReader alloc] initWithAsset:self->_asset
                                                       error:&error];
        if (!self->_reader) {
          [self fail:error.localizedDescription
                         ?: @"Could not open audio reader"
              generation:generation];
          return;
        }
        self->_reader.timeRange = CMTimeRangeMake(
            CMTimeMake(frame, SVSampleRate), kCMTimePositiveInfinity);
        self->_output = [[AVAssetReaderAudioMixOutput alloc]
            initWithAudioTracks:tracks
                  audioSettings:@{
                    AVFormatIDKey : @(kAudioFormatLinearPCM),
                    AVSampleRateKey : @(SVSampleRate),
                    AVNumberOfChannelsKey : @2,
                    AVLinearPCMBitDepthKey : @32,
                    AVLinearPCMIsFloatKey : @YES,
                    AVLinearPCMIsBigEndianKey : @NO,
                    AVLinearPCMIsNonInterleaved : @NO
                  }];
        self->_output.alwaysCopiesSampleData = NO;
        if (![self->_reader canAddOutput:self->_output]) {
          [self fail:@"Could not configure the PCM audio decoder"
              generation:generation];
          return;
        }
        [self->_reader addOutput:self->_output];
        if (![self->_reader startReading]) {
          [self fail:self->_reader.error.localizedDescription
                         ?: @"Could not decode audio"
              generation:generation];
          return;
        }
        self->_checkedFormat = NO;
        [self next:generation];
      } @catch (NSException *exception) {
        [self fail:exception.reason ?: @"Could not start audio decoding"
            generation:generation];
      }
    }
  });
}
- (SVAudioBlock)read:(float *)samples capacity:(int32_t)capacity {
  [_lock lock];
  if (_closed || _status < 0) {
    [_lock unlock];
    return (SVAudioBlock){-1, 0};
  }
  if (!_samples || capacity <= 0) {
    BOOL eof = _eof;
    [_lock unlock];
    return (SVAudioBlock){eof ? -2 : 0, 0};
  }
  NSUInteger remaining = _samples.length / SVFrameBytes - _offset;
  int32_t count = (int32_t)MIN(remaining, (NSUInteger)capacity);
  SVAudioBlock result = {count, _frame + (int64_t)_offset};
  memcpy(samples, (const char *)_samples.bytes + _offset * SVFrameBytes,
         (size_t)count * SVFrameBytes);
  _offset += (NSUInteger)count;
  BOOL next = _offset == _samples.length / SVFrameBytes;
  uint64_t generation = _generation;
  if (next)
    _samples = nil;
  [_lock unlock];
  if (next)
    dispatch_async(_queue, ^{
      [self next:generation];
    });
  return result;
}
- (void)stop {
  [_lock lock];
  ++_generation;
  _samples = nil;
  _eof = NO;
  [_lock unlock];
  dispatch_async(_queue, ^{
    [self cancelReader];
  });
}
- (void)close {
  [_lock lock];
  _closed = YES;
  [_lock unlock];
  [self stop];
  [_asset cancelLoading];
}
@end

void *sv_audio_open(const char *path) {
  @autoreleasepool {
    NSURL *url = [NSURL fileURLWithFileSystemRepresentation:path
                                                isDirectory:NO
                                              relativeToURL:nil];
    return (__bridge_retained void *)[[SVAudio alloc] initWithURL:url];
  }
}
void sv_audio_close(void *ref) {
  SVAudio *reader = (__bridge_transfer SVAudio *)ref;
  [reader close];
}
int32_t sv_audio_status(void *ref) { return [(__bridge SVAudio *)ref status]; }
const char *sv_audio_error(void *ref) {
  return [(__bridge SVAudio *)ref error];
}
void sv_audio_start(void *ref, int64_t frame) {
  [(__bridge SVAudio *)ref start:frame];
}
void sv_audio_stop(void *ref) { [(__bridge SVAudio *)ref stop]; }
SVAudioBlock sv_audio_read(void *ref, float *samples, int32_t capacity) {
  return [(__bridge SVAudio *)ref read:samples capacity:capacity];
}
