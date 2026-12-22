#include <yurba/display/gpu/device.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>

namespace yurba
{
	namespace display
	{
		namespace gpu
		{
			namespace
			{
				// SPIR-V opcodes and decorations read here
				constexpr uint32_t k_op_decorate = 71;
				constexpr uint32_t k_op_member_decorate = 72;
				constexpr uint32_t k_op_constant = 43;
				constexpr uint32_t k_op_variable = 59;
				constexpr uint32_t k_op_type_bool = 20;
				constexpr uint32_t k_op_type_int = 21;
				constexpr uint32_t k_op_type_float = 22;
				constexpr uint32_t k_op_type_vector = 23;
				constexpr uint32_t k_op_type_matrix = 24;
				constexpr uint32_t k_op_type_image = 25;
				constexpr uint32_t k_op_type_array = 28;
				constexpr uint32_t k_op_type_struct = 30;
				constexpr uint32_t k_op_type_pointer = 32;
				constexpr uint32_t k_dec_array_stride = 6;
				constexpr uint32_t k_dec_row_major = 4;
				constexpr uint32_t k_dec_matrix_stride = 7;
				constexpr uint32_t k_dec_builtin = 11;
				constexpr uint32_t k_dec_location = 30;
				constexpr uint32_t k_dec_binding = 33;
				constexpr uint32_t k_dec_offset = 35;
				constexpr uint32_t k_storage_uniform_constant = 0;
				constexpr uint32_t k_storage_input = 1;
				constexpr uint32_t k_storage_uniform = 2;

				struct spirv_module
				{
						std::map<uint32_t, std::vector<uint32_t>> types; // id -> [opcode, operands after the result id...]
						std::map<uint32_t, uint32_t> constants;
						std::map<uint32_t, uint32_t> binding;
						std::map<uint32_t, uint32_t> location;
						std::map<uint32_t, uint32_t> array_stride;
						std::set<uint32_t> builtin;
						std::map<std::pair<uint32_t, uint32_t>, uint32_t> member_offset;
						std::map<std::pair<uint32_t, uint32_t>, uint32_t> matrix_stride;
						std::set<std::pair<uint32_t, uint32_t>> row_major;

						struct variable
						{
								uint32_t id;
								uint32_t type;
								uint32_t storage;
						};

						std::vector<variable> variables;

						const std::vector<uint32_t>* type(uint32_t id) const
						{
							auto found = types.find(id);
							return found == types.end() ? nullptr : &found->second;
						}

						template<class M, class K>
						static uint32_t at(const M& map, const K& key)
						{
							auto found = map.find(key);
							return found == map.end() ? 0 : found->second;
						}

						uint32_t size_of(uint32_t id) const;
				};

				uint32_t spirv_module::size_of(uint32_t id) const
				{
					const std::vector<uint32_t>* t = type(id);
					if(!t) return 0;

					switch((*t)[0])
					{
					case k_op_type_bool:
						return 4;

					case k_op_type_int:
					case k_op_type_float:
						return t->size() > 1 ? (*t)[1] / 8 : 4;

					case k_op_type_vector:
					case k_op_type_matrix:
						return t->size() > 2 ? (*t)[2] * size_of((*t)[1]) : 0;

					case k_op_type_array:
					{
						if(t->size() < 3) return 0;

						const uint32_t length = at(constants, (*t)[2]);
						const uint32_t stride = array_stride.count(id) ? at(array_stride, id) : size_of((*t)[1]);
						return length * stride;
					}

					case k_op_type_struct:
					{
						uint32_t end = 0;
						for(uint32_t m = 0; m + 1 < t->size(); ++m)
						{
							const uint32_t member = (*t)[m + 1];
							uint32_t size = size_of(member);

							// a matrix takes its stride for each column (or row)
							const std::vector<uint32_t>* mt = type(member);
							if(mt && (*mt)[0] == k_op_type_matrix && matrix_stride.count({id, m}))
							{
								const std::vector<uint32_t>* column = type((*mt)[1]);
								const uint32_t rows = column && column->size() > 2 ? (*column)[2] : 4;
								size = at(matrix_stride, std::pair{id, m}) * (row_major.count({id, m}) ? rows : (*mt)[2]);
							}

							end = std::max(end, at(member_offset, std::pair{id, m}) + size);
						}

						return end;
					}

					default:
						return 0;
					}
				}

				bool parse(const std::vector<uint8_t>& code, spirv_module& out, std::string& error)
				{
					if(code.size() < 20 || code.size() % 4)
					{
						error = "not SPIR-V";
						return false;
					}

					std::vector<uint32_t> w(code.size() / 4);
					std::memcpy(w.data(), code.data(), code.size());
					if(w[0] != 0x07230203)
					{
						error = "not SPIR-V";
						return false;
					}

					for(size_t i = 5; i < w.size();)
					{
						const uint32_t count = w[i] >> 16;
						const uint32_t op = w[i] & 0xFFFF;
						if(count == 0 || i + count > w.size())
						{
							error = "broken SPIR-V";
							return false;
						}

						const uint32_t* o = &w[i + 1];
						switch(op)
						{
						case k_op_decorate:
							if(o[1] == k_dec_binding && count > 3)
								out.binding[o[0]] = o[2];
							else if(o[1] == k_dec_location && count > 3)
								out.location[o[0]] = o[2];
							else if(o[1] == k_dec_builtin)
								out.builtin.insert(o[0]);
							else if(o[1] == k_dec_array_stride && count > 3)
								out.array_stride[o[0]] = o[2];
							break;

						case k_op_member_decorate:
							if(o[2] == k_dec_offset && count > 4)
								out.member_offset[{o[0], o[1]}] = o[3];
							else if(o[2] == k_dec_matrix_stride && count > 4)
								out.matrix_stride[{o[0], o[1]}] = o[3];
							else if(o[2] == k_dec_row_major)
								out.row_major.insert({o[0], o[1]});
							break;

						case k_op_constant:
							if(count > 3) out.constants[o[1]] = o[2];
							break;

						case k_op_variable:
							out.variables.push_back({o[1], o[0], o[2]});
							break;

						default:
							if(op >= k_op_type_bool && op <= k_op_type_pointer && op != 31 && count > 1)
							{
								std::vector<uint32_t> t{op};
								t.insert(t.end(), o + 1, o + count - 1);
								out.types[o[0]] = std::move(t);
							}
							break;
						}

						i += count;
					}

					return true;
				}

				texture_shape shape_of(const spirv_module& m, uint32_t type_id)
				{
					const std::vector<uint32_t>* t = m.type(type_id);
					if(t && (*t)[0] == k_op_type_array) t = m.type((*t)[1]);

					if(!t || (*t)[0] != k_op_type_image || t->size() < 6) return texture_shape::tex2d;

					const uint32_t dim = (*t)[2];
					const uint32_t arrayed = (*t)[4];
					const uint32_t ms = (*t)[5];
					if(dim == 2) return texture_shape::tex3d;
					if(dim == 3) return texture_shape::cube;
					if(ms) return texture_shape::tex2d_ms;
					return arrayed ? texture_shape::tex2d_array : texture_shape::tex2d;
				}
			} // namespace

			bool reflect_spirv(const std::vector<uint8_t>& code, stage_bindings& out, std::vector<uint32_t>* inputs, std::string& error)
			{
				spirv_module m;
				if(!parse(code, m, error)) return false;

				out = {};
				if(inputs) inputs->clear();

				std::map<uint32_t, uint32_t> blocks;
				std::map<uint32_t, texture_shape> textures;
				std::set<uint32_t> samplers;

				for(const spirv_module::variable& v : m.variables)
				{
					const std::vector<uint32_t>* ptr = m.type(v.type);
					if(!ptr || (*ptr)[0] != k_op_type_pointer || ptr->size() < 3) continue;

					const uint32_t pointee = (*ptr)[2];
					if(v.storage == k_storage_input)
					{
						if(inputs && m.location.count(v.id) && !m.builtin.count(v.id))
							inputs->push_back(spirv_module::at(m.location, v.id));

						continue;
					}

					if((v.storage != k_storage_uniform_constant && v.storage != k_storage_uniform) || !m.binding.count(v.id)) continue;

					const uint32_t b = spirv_module::at(m.binding, v.id);
					if(b < k_constant_slots)
						blocks[b] = m.size_of(pointee);
					else if(b >= k_spirv_textures && b < k_spirv_textures + k_texture_units)
						textures[b - k_spirv_textures] = shape_of(m, pointee);
					else if(b >= k_spirv_samplers && b < k_spirv_samplers + k_texture_units)
						samplers.insert(b - k_spirv_samplers);
				}

				for(const auto& [b, size] : blocks)
				{
					out.constants.push_back(static_cast<uint8_t>(b));
					out.constant_sizes.push_back(size);
				}

				for(const auto& [unit, shape] : textures)
				{
					out.textures.push_back(static_cast<uint8_t>(unit));
					out.texture_shapes.push_back(shape);
				}

				for(uint32_t unit : samplers)
					out.sampler_units.push_back(static_cast<uint8_t>(unit));

				if(inputs) std::sort(inputs->begin(), inputs->end());

				return true;
			}
		} // namespace gpu
	} // namespace display
} // namespace yurba
