"""Where the firmware goes in flash, read from partitions_ota.csv."""

import csv
from pathlib import Path
from typing import NamedTuple

PARTITIONS = Path("partitions_ota.csv")


class Slot(NamedTuple):
    offset: int
    size: int


def first_app_slot(table: Path = PARTITIONS) -> Slot:
    """The slot a factory image fills; the other one has the same size."""
    with table.open(newline="") as f:
        rows = [[cell.strip() for cell in row] for row in csv.reader(f)]
    for row in rows:
        if len(row) >= 5 and not row[0].startswith("#") and row[1] == "app":
            return Slot(int(row[3], 0), int(row[4], 0))
    raise ValueError(f"no app partition in {table}")
