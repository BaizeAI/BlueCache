# Python Example

`nixl_doca_dma_proxy_example.py` demonstrates Host GPU ↔ DPU file transfer via the NIXL Python API using the `DOCA_DMA_PROXY` backend.

## Requirements

- NIXL Python package installed (`pip install nixl[cu12]` or `nixl[cu13]`)
- PyTorch with CUDA support
- DOCA runtime on the host
- DPU agent (`dpu_dma_copy`) running on the BlueField DPU

## Usage

Single push (Host GPU → DPU file):

```bash
python nixl_doca_dma_proxy_example.py \
    -o push -p 0000:1a:00.0 -f /tmp/test.bin -s 64 -g 0
```

Batch push (multiple segments):

```bash
python nixl_doca_dma_proxy_example.py \
    -o push -p 0000:1a:00.0 -f /tmp/test.bin -s 64 -g 0 --batch-size 8
```

Single pull (DPU file → Host GPU):

```bash
python nixl_doca_dma_proxy_example.py \
    -o pull -p 0000:1a:00.0 -f /tmp/test.bin -g 0 -O /tmp/test_pulled.bin
```

TCP fallback:

```bash
python nixl_doca_dma_proxy_example.py \
    -o push -p 0000:1a:00.0 -f /tmp/test.bin -s 64 -g 0 \
    -m tcp -d 192.168.100.2 -P 18517
```

## Notes

- The example registers GPU memory as `VRAM` and DPU-resident objects as `OBJ`.
- Make sure the memory types match what the `DOCA_DMA_PROXY` plugin supports.
