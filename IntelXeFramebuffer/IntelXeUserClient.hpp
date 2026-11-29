#pragma once

#include <IOKit/IOUserClient.h>

class IntelXePCI;

enum IntelXeUserClientSelector : uint32_t {
    kIntelXeSelectorSubmitBlitBatch = 0, // structIn: XeBlitRect[N] (N <= 500)
    kIntelXeSelectorGetInfo         = 1, // scalarOut: [width, height, stride, ggttOffset, submits]
    kIntelXeSelectorSetDisplayMode  = 2  // scalarIn[0]: 1 = IntelXe GPU surface, 0 = restore GOP desktop
};

class IntelXeUserClient : public IOUserClient {
    OSDeclareDefaultStructors(IntelXeUserClient)

public:
    bool initWithTask(task_t owningTask, void *securityToken, UInt32 type,
                      OSDictionary *properties) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn clientClose(void) override;
    IOReturn externalMethod(uint32_t selector,
                            IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *dispatch,
                            OSObject *target,
                            void *reference) override;

private:
    IntelXePCI *fProvider = nullptr;
    task_t      fTask     = nullptr;
};
