// Foundation and CoreFoundation: process info, collections, JSON, dates, regular expressions,
// and (with a URL as argument) an HTTP request through NSURLSession.
//   foundation [url]
#import <Foundation/Foundation.h>

int main(int argc, char **argv) {
    @autoreleasepool {
        int failures = 0;
        NSString *version = [[NSProcessInfo processInfo] operatingSystemVersionString];
        printf("%s\n", version.UTF8String);
        NSArray *sorted = [@[@3, @1, @2] sortedArrayUsingSelector:@selector(compare:)];
        NSData *json = [NSJSONSerialization dataWithJSONObject:@{@"sorted": sorted} options:0 error:nil];
        NSString *text = [[NSString alloc] initWithData:json encoding:NSUTF8StringEncoding];
        if (![text isEqualToString:@"{\"sorted\":[1,2,3]}"]) { printf("json: %s\n", text.UTF8String); ++failures; }
        NSDateFormatter *f = [NSDateFormatter new];
        f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
        f.timeZone = [NSTimeZone timeZoneForSecondsFromGMT:0];
        f.dateFormat = @"yyyy-MM-dd HH:mm";
        NSString *date = [f stringFromDate:[NSDate dateWithTimeIntervalSince1970:1700000000]];
        if (![date isEqualToString:@"2023-11-14 22:13"]) { printf("date: %s\n", date.UTF8String); ++failures; }
        NSRegularExpression *re = [NSRegularExpression regularExpressionWithPattern:@"([0-9]+)-([0-9]+)" options:0 error:nil];
        NSTextCheckingResult *m = [re firstMatchInString:@"build 25-342" options:0 range:NSMakeRange(0, 12)];
        if (!m || [@"build 25-342" substringWithRange:[m rangeAtIndex:2]].intValue != 342) { printf("regex failed\n"); ++failures; }
        NSMutableDictionary *d = [NSMutableDictionary dictionary];
        for (int i = 0; i < 100000; ++i) d[@(i)] = [NSString stringWithFormat:@"%d", i * 2];
        if ([d[@4242] intValue] != 8484) { printf("dictionary failed\n"); ++failures; }
        if (argc > 1) {
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            __block long got = -1;
            [[[NSURLSession sharedSession] dataTaskWithURL:[NSURL URLWithString:@(argv[1])]
                                         completionHandler:^(NSData *data, NSURLResponse *r, NSError *e) {
                got = e ? -1 : (long)data.length;
                if (e) printf("url: %s\n", e.localizedDescription.UTF8String);
                dispatch_semaphore_signal(done);
            }] resume];
            if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC))) printf("url: no answer in 30 s\n");
            printf("url: %ld bytes\n", got);
            if (got < 0) ++failures;
        }
        printf("foundation: %s\n", failures ? "FAILED" : "all right");
        return failures != 0;
    }
}
