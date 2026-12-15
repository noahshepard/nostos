#include "elf.h"

#include "aarch64.h"
#include "debug.h"
#include "file.h"
#include "fs/path.h"
#include "fs/vfs.h"
#include "kalloc.h"
#include "limits.h"
#include "memlayout.h"
#include "printf.h"
#include "utils.h"
#include "vm/cache.h"
#include "vm/mmu_init.h"
#include "vm/mmu_macros.h"
#include "vm/mmu_map.h"
#include "vm/mmu_regs.h"
#include "vm/mmu_switch.h"

void print_elf_header(const struct elf_header* ehdr) {
    printf("ELF header:\r\n");

    // Print magic number
    printf("\tMagic:\t\t\t");
    for (int i = 0; i < EI_NIDENT; ++i) {
        printf("%x ", ehdr->e_ident[i]);
    }
    printf("\r\n");

    // Print class
    printf("\tClass:\t\t\t");
    switch (ehdr->e_ident[EI_CLASS]) {
        case ELFCLASSNONE: {
            printf("Invalid");
            break;
        }
        case ELFCLASS32: {
            printf("ELF32");
            break;
        }
        case ELFCLASS64: {
            printf("ELF64");
            break;
        }
        default: {
            printf("Unsupported");
        }
    }
    printf("\r\n");

    // Print Data
    printf("\tData:\t\t\t");
    switch (ehdr->e_ident[EI_DATA]) {
        case ELFDATANONE: {
            printf("Invalid");
            break;
        }
        case ELFDATA2LSB: {
            printf("Two's complement, little endian");
            break;
        }
        case ELFDATA2MSB: {
            printf("Two's complement, big endian");
            break;
        }
        default: {
            printf("Unsupported");
        }
    }
    printf("\r\n");

    // Print version
    printf("\tVersion:\t\t");
    switch (ehdr->e_ident[EI_VERSION]) {
        case EV_NONE: {
            printf("%c (invalid)", '0' + EV_NONE);
            break;
        }
        case EV_CURRENT: {
            printf("%c (current)", '0' + EV_CURRENT);
            break;
        }
        default: {
            printf("Unsupported");
        }
    }
    printf("\r\n");

    // Print type
    printf("\tType:\t\t\t");
    switch (ehdr->e_type) {
        case ET_NONE: {
            printf("No file type");
            break;
        }
        case ET_REL: {
            printf("REL (Relocatable file)");
            break;
        }
        case ET_EXEC: {
            printf("EXEC (Executable file)");
            break;
        }
        case ET_DYN: {
            printf("DYN (Shared object file)");
            break;
        }
        case ET_CORE: {
            printf("CORE (Core file)");
            break;
        }
        case ET_LOPROC: {
            printf("LOPROC (Processor-specific)");
            break;
        }
        case ET_HIPROC: {
            printf("HIPROC (Processor-specific)");
            break;
        }
        default: {
            printf("Unsupported");
        }
    }
    printf("\r\n");

    // Print machine
    printf("\tMachine:\t\t");
    switch (ehdr->e_machine) {
        case ET_NONE: {
            printf("No machine");
            break;
        }
        case EM_M32: {
            printf("AT&T WE 32100");
            break;
        }
        case EM_SPARC: {
            printf("SPARC");
            break;
        }
        case EM_386: {
            printf("Intel architecture");
            break;
        }
        case EM_68K: {
            printf("Motorola 68000");
            break;
        }
        case EM_88K: {
            printf("Motorola 88000");
            break;
        }
        case EM_860: {
            printf("Intel 80860");
            break;
        }
        case EM_MIPS: {
            printf("MIPS RS3000 Big-Endian");
            break;
        }
        case EM_MIPS_RS4_BE: {
            printf("MIPS RS4000 Big-Endian");
            break;
        }
        case EM_AARCH64: {
            printf("AArch64");
            break;
        }
        default: {
            printf("Reserved for future use");
        }
    }
    printf("\r\n");

    // Print entry
    printf("\tEntry point address:\t%p\r\n", (uint64)ehdr->e_entry);

    // Print program headers
    printf("\nProgram headers:\r\n");
    for (int i = 0, offset = ehdr->e_phoff; i < ehdr->e_phnum;
         ++i, offset += sizeof(struct elf_prog_header)) {
        print_elf_prog_header((struct elf_prog_header*)((char*)ehdr + offset));
    }
}

void print_elf_prog_header(const struct elf_prog_header* ephdr) {
    // Print segment type
    switch (ephdr->p_type) {
        case PT_NULL: {
            printf("\t- Unused segment");
            break;
        }
        case PT_LOAD: {
            printf("\t- Loadable segment");
            break;
        }
        case PT_DYNAMIC: {
            printf("\t- Dynamic linking information segment");
            break;
        }
        case PT_INTERP: {
            printf("\t- Path name to an interpreter");
            break;
        }
        case PT_NOTE: {
            printf("\t- Auxiliary information segment");
            break;
        }
        case PT_SHLIB: {
            printf("\t- Unspecified segment");
            break;
        }
        case PT_PHDR: {
            printf("\t- Program header segment");
            break;
        }
        case PT_LOPROC:
        case PT_HIPROC: {
            printf("\t- Processor-specific segment");
            break;
        }
        default: {
            printf("\t- Unsupported segment type");
        }
    }

    printf(": ");

    // Print offset + size
    printf("%x -- %x (%d)\r\n", ephdr->p_offset,
           ephdr->p_offset + ephdr->p_filesz, ephdr->p_filesz);
}

// Apply relocations present in the .dynamic section. Each relocation
// refers to an address of a global variable or function in the
// program.  For each address, we add the process' base address
// (pa_start), so it points to the correct address after loading
void apply_relocations(void* pa_start, struct elf_header* ehdr) {
    for (int i = 0, offset = ehdr->e_phoff; i < ehdr->e_phnum;
         ++i, offset += sizeof(struct elf_prog_header)) {
        struct elf_prog_header* ph =
            (struct elf_prog_header*)((char*)ehdr + offset);

        if (ph->p_type != PT_DYNAMIC) {
            continue;
        }

        // Walk the dynamic section to find the relocation table.
        uint64 rela_vaddr = 0;
        uint64 rela_size = 0;
        for (struct elf_dyn* dyn =
                 (struct elf_dyn*)((char*)pa_start + ph->p_vaddr);
             dyn->d_tag != DT_NULL; dyn++) {
            if (dyn->d_tag == DT_RELA) {
                rela_vaddr = dyn->d_val;
            } else if (dyn->d_tag == DT_RELASZ) {
                rela_size = dyn->d_val;
            }
        }

        if (rela_vaddr == 0 || rela_size == 0) break;

        struct elf_rela* rela =
            (struct elf_rela*)((char*)pa_start + rela_vaddr);
        int nrela = rela_size / sizeof(struct elf_rela);

        for (int r = 0; r < nrela; r++) {
            uint32 type = ELF_R_TYPE(rela[r].r_info);
            if (type != R_AARCH64_RELATIVE) {
                panic("Unsupported relocation type: %d", type);
            }

            // Modify the address given by this relocation
            uint64* patch = (uint64*)((char*)pa_start + rela[r].r_offset);
            *patch = (uint64)pa_start + rela[r].r_addend;
        }

        return;  // Stop processing after .dynamic section is found (there is
                 // only one)
    }
}

static const char* get_name_ptr(const char* path) {
    const char* name = path;
    for (const char* c = path; *c != '\0'; c++) {
        if (*c == '/') {
            name = c + 1;
        }
    }
    return name;
}

#define ELF_BUF_ORDER 8
#define ELF_BUF_SIZE (PAGE_SIZE << ELF_BUF_ORDER)

int load_elf(proc_t* p, const char* path, const char** argv, int argc,
             size_t argv_size) {
    uint8* buf = kalloc_order(ELF_BUF_ORDER);
    if (!buf) {
        return -1;
    }

    struct vnode* dir;
    if (path_lookup(nullptr, "/bin", &dir) != 0) {
        kfree_order(buf, ELF_BUF_ORDER);
        return -1;
    }

    struct vnode* v;
    if (path_lookup(dir, path, &v) != 0) {
        kfree_order(buf, ELF_BUF_ORDER);
        vfs_put(dir);
        return -1;
    }

    vfs_put(dir);

    if (v->size > ELF_BUF_SIZE) {
        printf("ELF Loader: %s is larger than %d bytes\r\n", path,
               ELF_BUF_SIZE);
        vfs_put(v);
        kfree_order(buf, ELF_BUF_ORDER);
        return -1;
    }

    uint64 size = 0;
    int64 n;
    while ((n = vfs_read(v, size, buf + size, ELF_BUF_SIZE - size)) > 0) {
        size += (uint64)n;
    }
    vfs_put(v);
    if (n < 0) {
        kfree_order(buf, ELF_BUF_ORDER);
        return -1;
    }

    struct elf_header* ehdr = (struct elf_header*)buf;
    pagetable_t pt = nullptr;

    if (size < sizeof(struct elf_header)) {
        printf("ELF Loader: file too small for an ELF header\r\n");
        goto fail;
    }

    // Parse ELF header
    if (ehdr->e_ident[EI_MAG0] != ELFMAG0 ||
        ehdr->e_ident[EI_MAG1] != ELFMAG1 ||
        ehdr->e_ident[EI_MAG2] != ELFMAG2 ||
        ehdr->e_ident[EI_MAG3] != ELFMAG3) {
        printf("Invalid ELF magic: %x %x %x %x", ehdr->e_ident[EI_MAG0],
               ehdr->e_ident[EI_MAG1], ehdr->e_ident[EI_MAG2],
               ehdr->e_ident[EI_MAG3]);
        goto fail;
    }

    // Sanity checks
    if (ehdr->e_ident[EI_CLASS] != ELFCLASS64) {
        printf("Not a ELF64");
        goto fail;
    }
    if (ehdr->e_ident[EI_DATA] != ELFDATA2LSB) {
        printf("Unsupported endianess");
        goto fail;
    }
    if (ehdr->e_machine != EM_AARCH64) {
        printf("Machine is not AArch64");
        goto fail;
    }
    if (ehdr->e_phoff > size ||
        (uint64)ehdr->e_phnum * sizeof(struct elf_prog_header) >
            size - ehdr->e_phoff) {
        printf("ELF Loader: program headers extend past end of file\r\n");
        goto fail;
    }

    pt = pagetable_create();
    if (!pt) {
        goto fail;
    }
    // if (mmu_map_kernel(pt) < 0) {
    //     goto fail;
    // }

    // Load program headers in memory
    bool found = false;

    for (uint64 i = 0, offset = ehdr->e_phoff; i < ehdr->e_phnum;
         ++i, offset += sizeof(struct elf_prog_header)) {
        struct elf_prog_header* ph =
            (struct elf_prog_header*)((char*)ehdr + offset);

        // Only load loadable segments
        if (ph->p_type != PT_LOAD) {
            continue;
        }

        // Permission Checks
        uint64 desc = DESC_BASE_PAGE_ATTR;

        if (ph->p_flags & PF_W && ph->p_flags & PF_X) {
            printf("In program header: PF_W and PF_X set!\r\n");
            goto fail;
        }

        if (ph->p_flags & PF_W && ph->p_flags & PF_R) {
            desc |= DESC_AP_ALL_RW;
        } else if (ph->p_flags & PF_R) {
            desc |= DESC_AP_ALL_RO;
        }

        if (!(ph->p_flags & PF_X)) {
            desc |= DESC_NX_USER;
        }

        // Sanity checks
        if (ph->p_memsz < ph->p_filesz) {
            printf("In program header: memsz < filesz\r\n");
            goto fail;
        }
        if (ph->p_vaddr + ph->p_memsz < ph->p_vaddr) {
            printf("In program header: load would overflow\r\n");
            goto fail;
        }
        if (ph->p_vaddr % PAGE_SIZE != 0) {
            printf("In program header: vaddr not page aligned\r\n");
            goto fail;
        }
        if (ph->p_offset > size || ph->p_filesz > size - ph->p_offset) {
            printf("In program header: segment extends past end of file\r\n");
            goto fail;
        }

        found = true;

        void* src = (char*)ehdr + ph->p_offset;

        if (ph->p_vaddr < USER_MIN_VA ||
            ph->p_vaddr + ph->p_memsz > USER_CANVAS_BASE) {
            printf(
                "ELF Loader: [v_addr, v_addr + memsz] would sit outside of "
                "process mapping\r\n");
            goto fail;
        }

        for (size_t pg = 0; pg < PAGE_ALIGN_UP(ph->p_memsz); pg += PAGE_SIZE) {
            void* kpage = kalloc();
            if (!kpage) {
                goto fail;
            }

            memset(kpage, 0, PAGE_SIZE);

            if (pagetable_add_mapping(pt, ph->p_vaddr + pg,
                                      mmu_ptr_to_pa(kpage), desc) < 0) {
                kfree(kpage);
                goto fail;
            }
        }

        if (copy_to_address_space(
                pt, ph->p_vaddr, src, ph->p_filesz,
                ((ph->p_flags & PF_R) && (ph->p_flags & PF_X))) < 0) {
            goto fail;
        }
    }

    if (!found) {
        printf("ELF Loader: no PT_LOAD segment in %s\r\n", path);
        goto fail;
    }

    for (size_t pg = 0; pg < PAGE_ALIGN_UP(USER_STACK_SIZE); pg += PAGE_SIZE) {
        void* kpage = kalloc();
        if (!kpage) {
            goto fail;
        }
        memset(kpage, 0, PAGE_SIZE);

        if (pagetable_add_mapping(pt, USER_STACK_TOP - PAGE_SIZE - pg,
                                  mmu_ptr_to_pa(kpage),
                                  DESC_RW_PAGE_ATTR) < 0) {
            kfree(kpage);
            goto fail;
        }
    }

    char* argv_pos =
        (char*)(uintptr_t)(USER_STACK_TOP - 16 -
                           ((argv_size + sizeof(int64) + sizeof(char*) + 15) /
                            16) *
                               16);

    // coppies argc
    copy_to_address_space(pt, (vaddr_t)argv_pos, &argc, sizeof(int), false);

    // copies str data for argv
    char* uargv[PROC_MAX_ARGS + 1];
    char* pos = argv_pos + sizeof(int64) + ((size_t)argc + 1) * sizeof(char*);
    int i = 0;
    for (; i < argc && argv[i] != nullptr; i++) {
        size_t sz = strlen(argv[i]) + 1;
        copy_to_address_space(pt, (vaddr_t)pos, argv[i], sz, false);
        uargv[i] = pos;
        pos += sz;
    }
    uargv[i] = nullptr;

    // copies argv[]
    copy_to_address_space(pt, (vaddr_t)(argv_pos + sizeof(int64)), uargv,
                          (i + 1) * sizeof(char*), false);

    p->pt_l0 = pt;

    context_t* context =
        (context_t*)((KSTACK_START + (p->pid + 1) * KSTACK_SIZE) -
                     sizeof(context_t));
    memset(context, 0, 248);  // zeros x0-x30 (including fp + lr)
    context->elr_el1 = ehdr->e_entry;
    context->spsr_el1 = SPSR_USER;
    context->sp_el0 = (uintptr_t)argv_pos;
    context->gprs[0] = (int64)argc;  // puts argc in x0
    context->gprs[1] =
        (uintptr_t)(argv_pos + sizeof(int64));  // puts argv[] in x1
    p->context = context;

    strcpy_s(p->name, PROC_MAX_NAME_SIZE, get_name_ptr(path));

    DEBUG(printf("loaded ELF for prog: %s\r\nargc: %d, arg offset: %lx\r\n",
                 p->name, argc, argv_pos));

    kfree_order(buf, ELF_BUF_ORDER);
    return 0;

fail:
    pagetable_destroy(pt);
    kfree_order(buf, ELF_BUF_ORDER);
    return -1;
}
