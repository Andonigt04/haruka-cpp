#pragma once
/**
 * ASIGNADOR ESCALONADO: cada reserva empieza en un desplazamiento DISTINTO dentro de su página.
 *
 * Los arrays grandes (≥ ~128 KB) los da glibc con mmap: TODOS empiezan en página + 16. Un bucle que lee
 * h[c], bed[c], fric[c]… y escribe q[l] con el mismo índice toca direcciones con los mismos 12 bits bajos:
 * caen en el mismo conjunto de la caché L1 y el procesador confunde cargas con almacenes (4K aliasing).
 * Medido en `WaterColumns` (columns_nh_parallel, 2026-10-25): ~3 ms de 43 según malloc los pusiera en el
 * heap o en mmap — lotería que cambiaba con cualquier realloc. Aquí cada reserva rota su inicio por 63
 * líneas de caché (64 B … 4032 B): dos arrays seguidos nunca empiezan igual.
 *
 * Cuesta una página de más por reserva: solo para arrays GRANDES y calientes.
 */
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>

namespace Haruka::Core {

namespace detail {
inline size_t nextStaggerBytes() {
    static std::atomic<uint32_t> counter{ 0 };
    const uint32_t c = counter.fetch_add(1, std::memory_order_relaxed);
    return 64u * (1u + (c * 29u) % 63u);   // 29 primo con 63: recorre las 63 líneas antes de repetir
}
}

template <class T>
struct StaggeredAllocator {
    using value_type = T;
    static constexpr size_t kAlign = 64;
    static constexpr size_t kPage = 4096;

    StaggeredAllocator() noexcept = default;
    template <class U> StaggeredAllocator(const StaggeredAllocator<U>&) noexcept {}

    T* allocate(size_t n) {
        static_assert(alignof(T) <= kAlign, "StaggeredAllocator: alineación mayor que una línea de caché");
        const size_t off = detail::nextStaggerBytes();   // ≥ 64: deja sitio al puntero original
        char* raw = static_cast<char*>(::operator new(n * sizeof(T) + kPage, std::align_val_t{ kAlign }));
        char* p = raw + off;
        reinterpret_cast<char**>(p)[-1] = raw;
        return reinterpret_cast<T*>(p);
    }
    void deallocate(T* p, size_t) noexcept {
        char* raw = reinterpret_cast<char**>(p)[-1];
        ::operator delete(raw, std::align_val_t{ kAlign });
    }

    template <class U> bool operator==(const StaggeredAllocator<U>&) const noexcept { return true; }
    template <class U> bool operator!=(const StaggeredAllocator<U>&) const noexcept { return false; }
};

}
