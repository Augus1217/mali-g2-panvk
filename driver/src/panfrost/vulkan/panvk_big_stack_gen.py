# Copyright 2026 mali-g2-project
# SPDX-License-Identifier: MIT
"""Writes the entry points that go to a stack of the driver's when the application's is too small (panvk_big_stack.h)."""

import argparse
import re
import sys

# Called all the time, and shallow: tools/smallstack/check.sh runs these on 16 KiB. What they compile now and then goes to the
# driver's stack from inside the driver.
DIRECT = re.compile(r'''Cmd(Bind|Set|Push|Draw|Dispatch|PipelineBarrier|WriteTimestamp|WaitEvents|ResetEvent|BeginQuery|EndQuery|
    BeginDebug|EndDebug|InsertDebug|DebugMarker)\w*|
    WaitForFences|GetFenceStatus|ResetFences|GetSemaphoreCounterValue|WaitSemaphores|SignalSemaphore|GetEventStatus|SetEvent|
    ResetEvent|MapMemory2?|UnmapMemory2?|FlushMappedMemoryRanges|InvalidateMappedMemoryRanges|AllocateDescriptorSets|
    FreeDescriptorSets|UpdateDescriptorSet\w*|GetDescriptorEXT|GetDeviceQueue2?|GetBufferDeviceAddress|SetDebugUtils\w*|
    DebugMarkerSet\w*|Get\w*ProcAddr''', re.X)

HEAD = '''/* From panvk_big_stack_gen.py. */
#include "panvk_big_stack.h"
#include "panvk_device.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"

#include "vk_command_buffer.h"
#include "vk_dispatch_table.h"
#include "vk_queue.h"

#define NEXT_VkInstance(h) (&container_of(vk_instance_from_handle(h), struct panvk_instance, vk)->stack_next)
#define NEXT_VkPhysicalDevice(h) \\
   (&container_of(vk_physical_device_from_handle(h), struct panvk_physical_device, vk)->stack_next)
#define NEXT_OF(d) (&container_of(d, struct panvk_device, vk)->stack_next)
#define NEXT_VkDevice(h) NEXT_OF(vk_device_from_handle(h))
#define NEXT_VkQueue(h) NEXT_OF(vk_queue_from_handle(h)->base.device)
#define NEXT_VkCommandBuffer(h) NEXT_OF(vk_command_buffer_from_handle(h)->base.device)
'''


def level(e):
    if e.is_device_entrypoint():
        return 'device'
    return 'physical_device' if e.is_physical_device_entrypoint() else 'instance'


def write(out, e):
    n, void, handle = e.name, e.return_type == 'void', e.params[0]
    fields = ['const struct vk_%s_dispatch_table *next' % level(e)]
    for p in e.params:
        fields.append('const %s *%s' % (p.type, p.name) if '[' in p.decl else p.decl)
    if not void:
        fields.append('%s result' % e.return_type)
    out.write('\nstruct args_%s {\n%s};\n' % (n, ''.join('   %s;\n' % f for f in fields)))
    out.write('static void\nrun_%s(void *data)\n{\n   struct args_%s *a = data;\n   %sa->next->%s(%s);\n}\n' % (
        n, n, '' if void else 'a->result = ', n, ', '.join('a->' + p.name for p in e.params)))
    out.write('static VKAPI_ATTR %s VKAPI_CALL\nbig_%s(%s)\n{\n' % (e.return_type, n, e.decl_params()))
    if n in ('DestroyInstance', 'DestroyDevice'):
        out.write('   if (!%s)\n      return;\n' % handle.name)
    out.write('   const struct vk_%s_dispatch_table *next = NEXT_%s(%s);\n' % (level(e), handle.type, handle.name))
    call = 'next->%s(%s)' % (n, e.call_params())
    out.write('   if (panvk_stack_enough()) {\n      %s;\n      return;\n   }\n' % call if void else
              '   if (panvk_stack_enough())\n      return %s;\n' % call)
    out.write('   struct args_%s a = {next, %s};\n   panvk_big_stack_run(run_%s, &a);\n%s}\n' % (
        n, e.call_params(), n, '' if void else '   return a.result;\n'))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--import-path', required=True)
    parser.add_argument('--xml', required=True)
    parser.add_argument('--out', required=True)
    parser.add_argument('--beta', required=True)
    parser.add_argument('--list-direct', action='store_true')
    args = parser.parse_args()
    sys.path.insert(0, args.import_path)
    from vk_entrypoints import get_entrypoints_from_xml

    points = [e for e in get_entrypoints_from_xml([args.xml], args.beta) if not e.alias and
              e.params and e.params[0].type in ('VkInstance', 'VkPhysicalDevice', 'VkDevice', 'VkQueue', 'VkCommandBuffer')]
    if args.list_direct:
        with open(args.out, 'w', encoding='utf-8') as out:
            for e in points:
                if DIRECT.fullmatch(e.name):
                    out.write('vk%s\n' % e.name)
                    for a in e.aliases:
                        out.write('vk%s\n' % a.name)
        return
    points = [e for e in points if not DIRECT.fullmatch(e.name)]

    with open(args.out, 'w', encoding='utf-8') as out:
        out.write(HEAD)
        for e in points:
            if e.guard:
                out.write('\n#ifdef %s' % e.guard)
            write(out, e)
            if e.guard:
                out.write('#endif\n')
        for kind in ('instance', 'physical_device', 'device'):
            out.write('\nvoid\npanvk_big_stack_wrap_%s(struct vk_%s_dispatch_table *table,\n'
                      '      struct vk_%s_dispatch_table *next)\n{\n   *next = *table;\n'
                      '   if (!panvk_big_stack_wanted())\n      return;\n' % (kind, kind, kind))
            for e in points:
                if level(e) != kind:
                    continue
                if e.guard:
                    out.write('#ifdef %s\n' % e.guard)
                out.write('   if (table->%s)\n      table->%s = big_%s;\n' % (e.name, e.name, e.name))
                if e.guard:
                    out.write('#endif\n')
            out.write('}\n')


if __name__ == '__main__':
    main()
