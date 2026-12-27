# Delta DEM UI workbench container (CPU build; mount /app/output to persist runs)
FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    cmake g++ make libgomp1 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DDELTA_USE_AMREX=OFF \
      -DDELTA_ENABLE_GPU=OFF -DDELTA_ENABLE_OPENMP=ON \
    && cmake --build build -j"$(nproc)" --target delta delta2d

FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    python3 ca-certificates libgomp1 libstdc++6 && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY --from=build /src/build/delta /app/delta
COPY --from=build /src/build/delta2d /app/delta2d
COPY --from=build /src/examples /app/examples
COPY --from=build /src/ui /app/ui
COPY --from=build /src/input /app/input
RUN mkdir -p /app/output /app/scenarios /app/assets
ENV PYTHONPATH=/app/ui
EXPOSE 8765
CMD ["python3", "-m", "delta_ui", "--binary", "/app/delta", "--workspace", "/app", "--host", "0.0.0.0", "--allow-remote", "--port", "8765"]
