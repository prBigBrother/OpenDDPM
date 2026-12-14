#pragma once
struct FakeAccessory {char ID[18]="00:00:00:00:00:00";};
struct HAPClient {static inline FakeAccessory accessory{};static unsigned nAdminControllers(){return 1;}};
