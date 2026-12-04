// macOS transport: Apple's IOUSBHost framework, on the device's vendor-specific
// "Focusrite Control" interface. Apple's audio driver uses the audio interfaces only and
// leaves this one free; Focusrite Control 2 opens it while it runs.

#include "tormix/scarlett2/client.hpp"

#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOUSBHost/IOUSBHost.h>

#include <condition_variable>
#include <deque>
#include <format>
#include <memory>
#include <mutex>

#if !__has_feature(objc_arc)
#error "usb_mac.mm needs ARC (-fobjc-arc)"
#endif

namespace tormix::scarlett2 {

namespace {

std::string describe(NSError* e) {
  if (!e) return "unknown error";
  return std::format("{} (code {:#x})", e.localizedDescription.UTF8String, static_cast<unsigned>(e.code));
}

// What the interrupt reads share with their completion blocks. The blocks hold it, so one
// that runs after the transport has gone (an abort completing late) finds it still there.
struct Notifications {
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::uint32_t> words;
  bool closing = false;
  IOUSBHostPipe* pipe = nil;
  NSMutableData* buffer = nil;
};

// Keeps one read pending on the interrupt endpoint; each completion queues the word and
// starts the next read, until the transport closes.
void arm(const std::shared_ptr<Notifications>& n) {
  {
    std::lock_guard lock(n->m);
    if (n->closing) return;
  }
  NSError* err = nil;
  const BOOL ok = [n->pipe enqueueIORequestWithData:n->buffer
                                  completionTimeout:0
                                              error:&err
                                  completionHandler:^(IOReturn status, NSUInteger bytes) {
                                    {
                                      std::lock_guard lock(n->m);
                                      if (n->closing) return;
                                      if (status == kIOReturnSuccess && bytes >= 4) {
                                        const auto* p = static_cast<const std::uint8_t*>(n->buffer.bytes);
                                        n->words.push_back(readLe32(std::span(p, bytes), 0));
                                      }
                                    }
                                    n->cv.notify_all();
                                    if (status == kIOReturnSuccess || status == kIOReturnUnderrun) arm(n);
                                  }];
  // Not queued (the device went): no more notifications. The client's requests time out and
  // it reconnects; nothing waits for one that can't come.
  if (!ok) NSLog(@"Tormix: Scarlett notifications stopped: %s", describe(err).c_str());
}

class MacTransport final : public Transport {
 public:
  MacTransport(IOUSBHostInterface* iface, IOUSBHostPipe* pipe, std::uint16_t maxPacket, int number)
      : iface_(iface), notes_(std::make_shared<Notifications>()), number_(number) {
    notes_->pipe = pipe;
    notes_->buffer = [NSMutableData dataWithLength:std::max<std::uint16_t>(maxPacket, 8)];
    arm(notes_);
  }

  ~MacTransport() override {
    {
      std::lock_guard lock(notes_->m);
      notes_->closing = true;  // no block queues or re-arms from here on
    }
    [notes_->pipe abortWithOption:IOUSBHostAbortOptionSynchronous error:nil];
    [iface_ destroy];
  }

  std::expected<void, std::string> controlOut(std::uint8_t request, std::span<const std::uint8_t> data) override {
    IOUSBDeviceRequest req{};
    req.bmRequestType = 0x21;  // OUT, class, interface
    req.bRequest = request;
    req.wValue = 0;
    req.wIndex = static_cast<std::uint16_t>(number_);
    req.wLength = static_cast<std::uint16_t>(data.size());
    NSMutableData* d = [NSMutableData dataWithBytes:data.data() length:data.size()];
    NSUInteger done = 0;
    NSError* err = nil;
    if (![iface_ sendDeviceRequest:req data:d bytesTransferred:&done completionTimeout:1.0 error:&err])
      return std::unexpected(describe(err));
    if (done != data.size()) return std::unexpected(std::format("sent {} of {} bytes", done, data.size()));
    return {};
  }

  std::expected<std::vector<std::uint8_t>, std::string> controlIn(std::uint8_t request, std::uint16_t length) override {
    IOUSBDeviceRequest req{};
    req.bmRequestType = 0xA1;  // IN, class, interface
    req.bRequest = request;
    req.wValue = 0;
    req.wIndex = static_cast<std::uint16_t>(number_);
    req.wLength = length;
    NSMutableData* d = [NSMutableData dataWithLength:length];
    NSUInteger done = 0;
    NSError* err = nil;
    if (![iface_ sendDeviceRequest:req data:d bytesTransferred:&done completionTimeout:1.0 error:&err])
      return std::unexpected(describe(err));
    const auto* p = static_cast<const std::uint8_t*>(d.bytes);
    return std::vector<std::uint8_t>(p, p + done);
  }

  std::optional<std::uint32_t> waitNotification(std::chrono::milliseconds timeout) override {
    std::unique_lock lock(notes_->m);
    if (!notes_->cv.wait_for(lock, timeout, [&] { return !notes_->words.empty(); })) return std::nullopt;
    const auto v = notes_->words.front();
    notes_->words.pop_front();
    return v;
  }

 private:
  IOUSBHostInterface* iface_;
  std::shared_ptr<Notifications> notes_;
  int number_;
};

}  // namespace

std::expected<UsbDevice, std::string> openUsb() {
  @autoreleasepool {
    // macOS USB matching only takes certain key combinations, so list every interface and
    // pick the Focusrite vendor interface of a known model ourselves.
    auto number = [](io_service_t s, CFStringRef key) -> long {
      long v = -1;
      if (CFTypeRef t = IORegistryEntryCreateCFProperty(s, key, kCFAllocatorDefault, 0)) {
        if (CFGetTypeID(t) == CFNumberGetTypeID()) CFNumberGetValue(static_cast<CFNumberRef>(t), kCFNumberLongType, &v);
        CFRelease(t);
      }
      return v;
    };
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOUSBHostInterface"), &it) != KERN_SUCCESS)
      return std::unexpected("can't list USB interfaces");
    io_service_t service = 0;
    const Model* found = nullptr;
    while ((service = IOIteratorNext(it))) {
      if (number(service, CFSTR("idVendor")) == kFocusriteVendorId &&
          number(service, CFSTR("bInterfaceClass")) == 255) {
        found = findModel(static_cast<std::uint16_t>(number(service, CFSTR("idProduct"))));
        if (found) break;
      }
      IOObjectRelease(service);
    }
    IOObjectRelease(it);
    if (found) {
      const Model& model = *found;
      UsbDevice dev;
      dev.model = &model;
      if (CFTypeRef s = IORegistryEntrySearchCFProperty(service, kIOServicePlane, CFSTR("USB Serial Number"),
                                                        kCFAllocatorDefault, kIORegistryIterateRecursively |
                                                                                 kIORegistryIterateParents)) {
        if (CFGetTypeID(s) == CFStringGetTypeID()) dev.serial = [(__bridge NSString*)s UTF8String];
        CFRelease(s);
      }

      dispatch_queue_t queue = dispatch_queue_create("tormix.scarlett2.usb", DISPATCH_QUEUE_SERIAL);
      NSError* err = nil;
      IOUSBHostInterface* iface = [[IOUSBHostInterface alloc] initWithIOService:service
                                                                        options:IOUSBHostObjectInitOptionsNone
                                                                          queue:queue
                                                                          error:&err
                                                                interestHandler:nil];
      IOObjectRelease(service);
      if (!iface) {
        return std::unexpected(std::format(
            "{} found, but its control interface can't be opened: {}. Is Focusrite Control 2 running?", model.name,
            describe(err)));
      }

      const IOUSBInterfaceDescriptor* ifd = iface.interfaceDescriptor;
      const IOUSBEndpointDescriptor* ep =
          IOUSBGetNextEndpointDescriptor(iface.configurationDescriptor, ifd, nullptr);
      if (!ep || (ep->bEndpointAddress & 0x80) == 0) {
        [iface destroy];
        return std::unexpected(std::format("{}: the control interface has no interrupt endpoint", model.name));
      }
      IOUSBHostPipe* pipe = [iface copyPipeWithAddress:ep->bEndpointAddress error:&err];
      if (!pipe) {
        [iface destroy];
        return std::unexpected(std::format("{}: can't open the notification endpoint: {}", model.name, describe(err)));
      }
      dev.interfaceNumber = ifd->bInterfaceNumber;
      dev.transport = std::make_unique<MacTransport>(iface, pipe, ep->wMaxPacketSize, ifd->bInterfaceNumber);
      return dev;
    }
    return std::unexpected("no supported Focusrite Scarlett is connected (known: Scarlett 18i20 2nd Gen)");
  }
}

}  // namespace tormix::scarlett2
