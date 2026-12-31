// The GPU on Linux (docs/launcher-linux.md): what a Vulkan loader lists, read through fake-vulkan
// standing in for libvulkan.so.1, and the pick among a laptop's or desktop's GPUs. Linux only.
#include "HardwareInfo.h"
#include "Runner.h"

#include <QTest>

using VulkanGpus::Gpu;
using VulkanGpus::Type;

namespace {
const QString kLoader = QStringLiteral(XSEMU_FAKE_VULKAN);
}

class TestHardwareInfo : public QObject {
    Q_OBJECT

private slots:
    void cleanup()
    {
        qunsetenv("FAKE_VULKAN_DEVICES");
        qunsetenv("FAKE_VULKAN_FAIL");
        qunsetenv("FAKE_VULKAN_APPEARS");
    }

    // A GPU that shows up between the count and the list makes the list VK_INCOMPLETE: it is asked
    // again, so the pick never works from part of the list.
    void aGpuThatAppearsMidwayIsStillListed()
    {
        qputenv("FAKE_VULKAN_DEVICES", "integrated|8086|512|Intel(R) UHD Graphics 770 (ADL-S GT1);discrete|10de|10240|NVIDIA GeForce RTX 3080");
        qputenv("FAKE_VULKAN_APPEARS", "1");
        const QList<Gpu> gpus = VulkanGpus::list(kLoader);
        QCOMPARE(gpus.size(), 2);
        QCOMPARE(VulkanGpus::pick(gpus)->name, QStringLiteral("NVIDIA GeForce RTX 3080"));
    }

    void theLoaderListsEachGpu()
    {
        qputenv("FAKE_VULKAN_DEVICES", "integrated|8086|512|Intel(R) UHD Graphics 770 (ADL-S GT1);discrete|10de|10240|NVIDIA GeForce RTX 3080;cpu|10005|0|llvmpipe (LLVM 19.1.1, 256 bits)");
        const QList<Gpu> gpus = VulkanGpus::list(kLoader);
        QCOMPARE(gpus.size(), 3);
        QCOMPARE(gpus[1].name, QStringLiteral("NVIDIA GeForce RTX 3080"));
        QCOMPARE(gpus[1].vendorId, Runners::kVendorNvidia);
        QCOMPARE(gpus[1].type, Type::Discrete);
        QCOMPARE(gpus[1].deviceLocalBytes, 10240ULL << 20);
        QCOMPARE(gpus[0].type, Type::Integrated);
        QCOMPARE(gpus[2].type, Type::Cpu);

        const auto chosen = VulkanGpus::pick(gpus);
        QVERIFY(chosen);
        QCOMPARE(chosen->name, QStringLiteral("NVIDIA GeForce RTX 3080"));
    }

    void noLoaderNoInstanceNoGpus()
    {
        QVERIFY(VulkanGpus::list(QStringLiteral("/nonexistent/libvulkan.so.1")).isEmpty());
        qputenv("FAKE_VULKAN_DEVICES", "discrete|1002|16384|AMD Radeon RX 9070 XT (RADV GFX1201)");
        qputenv("FAKE_VULKAN_FAIL", "1");
        QVERIFY(VulkanGpus::list(kLoader).isEmpty());
        qunsetenv("FAKE_VULKAN_FAIL");
        QCOMPARE(VulkanGpus::list(kLoader).size(), 1);
        qputenv("FAKE_VULKAN_DEVICES", "");
        QVERIFY(VulkanGpus::list(kLoader).isEmpty());
    }

    // The system's own loader, when there is one: whatever its drivers list (a CI runner has at most a
    // CPU renderer), each entry has a name and the read returns.
    void theSystemLoaderIsRead()
    {
        for (const Gpu& gpu : VulkanGpus::list(QStringLiteral("libvulkan.so.1")))
            QVERIFY(!gpu.name.isEmpty());
    }

    void thePickPrefersADiscreteCardWithTheMostMemory()
    {
        const Gpu igpu{QStringLiteral("AMD Radeon 780M (RADV PHOENIX)"), Runners::kVendorAmd, Type::Integrated, 2ULL << 30};
        const Gpu small{QStringLiteral("NVIDIA GeForce GTX 1650"), Runners::kVendorNvidia, Type::Discrete, 4ULL << 30};
        const Gpu big{QStringLiteral("AMD Radeon RX 7900 XTX (RADV NAVI31)"), Runners::kVendorAmd, Type::Discrete, 24ULL << 30};
        const Gpu cpu{QStringLiteral("llvmpipe (LLVM 19.1.1, 256 bits)"), 0x10005, Type::Cpu, 0};
        QCOMPARE(VulkanGpus::pick({igpu, small, big})->name, big.name);
        QCOMPARE(VulkanGpus::pick({igpu, small})->name, small.name);
        QCOMPARE(VulkanGpus::pick({cpu, igpu})->name, igpu.name);
        QVERIFY(!VulkanGpus::pick({cpu}));
        QVERIFY(!VulkanGpus::pick({}));
    }
};

QTEST_GUILESS_MAIN(TestHardwareInfo)
#include "tst_hardwareinfo.moc"
