# syntax=docker/dockerfile:1.7
# Build from repository root with a REQUIRED named context:
# docker buildx build --platform linux/amd64 --provenance=false \
#   --build-context xyo_runtime=/absolute/path/to/prebuilt-runtime \
#   -f deploy/web-aot/Dockerfile -t xyo-web-aot:local --load .
# xyo_runtime is supplied by the operator, not downloaded or compiled here.
FROM public.ecr.aws/lambda/python:3.12

COPY --from=xyo_runtime / /opt/xyo/runtime/
COPY tools/web-aot/ /opt/xyo/tools/web-aot/
COPY deploy/web-aot/handler.py ${LAMBDA_TASK_ROOT}/handler.py

# Fixed prebuilt assets; native Node must run on AL2023/linux-amd64.
# No LLVM/emcc build or network toolchain installation occurs at invocation time.
RUN python3 -c "from pathlib import Path; r=Path('/opt/xyo/runtime'); assert Path('/opt/xyo/tools/web-aot/build.py').is_file(); assert all((r / f).is_file() for f in ('compiler.js', 'compiler.wasm', 'browser.js', 'browser.wasm', 'runtime.json', 'bin/node'))" \
    && /opt/xyo/runtime/bin/node --version

ENV PATH="/opt/xyo/runtime/bin:${PATH}"
ENV PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1
CMD ["handler.lambda_handler"]
