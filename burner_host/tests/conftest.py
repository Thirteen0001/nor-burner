import os
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from unified_host.client import BurnerClient  # noqa: E402
from unified_host.sim.device import SimDevice, SimTransport  # noqa: E402


def make_client(scenario="iqr", **kw):
    device = SimDevice(scenario, **kw)
    client = BurnerClient(SimTransport(device))
    client.connect()
    return client, device


@pytest.fixture
def sim():
    client, device = make_client()
    yield client, device
    client.close()


@pytest.fixture
def small(sim):
    """把槽 4 换成一片 1MB 的小芯片，测试跑得快。"""
    from unified_host.sim.device import SimChip

    client, device = sim
    device.chips[4] = SimChip("TEST1M", [0xC2, 0x7E], 1024 * 1024, 64 * 1024, seed=5, fill=0.5)
    return client, device, client.chip_info(4)
