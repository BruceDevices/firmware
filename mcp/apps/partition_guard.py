"""Fail closed before shipping/flashing images that cross the app partition."""
from pathlib import Path
import csv,struct,sys

def app_partition(path):
    for row in csv.reader(Path(path).read_text().splitlines()):
        if not row or row[0].lstrip().startswith('#'):continue
        row=[s.strip() for s in row]
        if row[1]=='app':return int(row[3],0),int(row[4],0)
    raise ValueError('Application partition missing')

def verify_merged(image,partition_csv):
    offset,capacity=app_partition(partition_csv)
    size=Path(image).stat().st_size
    if size>offset+capacity:raise ValueError(f'Unsafe merged image: {size} bytes crosses application end {offset+capacity}; filesystem starts there')
    return {'image_bytes':size,'app_offset':offset,'app_capacity':capacity,'remaining_bytes':offset+capacity-size}

if __name__=='__main__':
    print(verify_merged(sys.argv[1],sys.argv[2]))
